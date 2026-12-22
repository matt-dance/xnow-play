// SPDX-License-Identifier: GPL-3.0-or-later
#include "app.hpp"
#include "http.hpp"
#include "platform.h"
#include "random.hpp"
#include "secure_store.hpp"
#include "stream/stream.hpp"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
namespace opennow {
namespace {
// The cloud session this app started. Written once it exists and removed once NVIDIA confirms it
// ended, so a crash or a failed DELETE is cleaned up on the next start instead of using play time.
struct SessionRecord {char magic[8]="ONSESS1",id[128]{},control[512]{};};
std::string newDeviceId() {
    unsigned char r[16];if(!randomBytes(r,sizeof(r)))return {};
    r[6]=(r[6]&15)|64;r[8]=(r[8]&63)|128;
    char id[37];std::snprintf(id,sizeof(id),"%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
        r[0],r[1],r[2],r[3],r[4],r[5],r[6],r[7],r[8],r[9],r[10],r[11],r[12],r[13],r[14],r[15]);
    return id;
}
}
struct App::Worker {
    enum class Kind {signIn,signOut,launch,page,back,preferences,measure};
    struct Command {Kind kind;int value=0;};
    Worker(VideoSink& v,AudioSink& a,const Device& d):media(v,a),stream(media),
        login(Http::request,&http,opennow_storage_file("account.bin")),cloud(Http::request,&http,Http::allowCloudEndpoint) {
        limits.device=d;preferences=loadPreferences(opennow_storage_file("settings.txt"),limits);
        view.preferences=wanted=preferences;view.limits=limits;
    }
    Http http,refreshHttp;
    Media media;Stream stream;Login login;Cloud cloud;
    char device[37]{};
    std::thread thread;std::atomic_bool quit{false};
    mutable std::mutex lock; // guards the fields down to `rumble`
    Snapshot view;Preferences wanted;std::deque<Command> commands;GamepadState pad;std::optional<Rumble> rumble;
    // Worker thread only.
    Preferences preferences;Limits limits;std::uint64_t planDue=0;
    std::string failure;bool libraryLoaded=false,recorded=false,cleanupPending=false;
    std::uint64_t nextStats=0,nextCleanup=0;unsigned lastFrames=0,lastBytes=0,lastShown=0;std::string stats;

    void post(Kind kind,int value=0) {std::lock_guard g(lock);commands.push_back({kind,value});}
    void show(Screen screen,const char* message) {std::lock_guard g(lock);view.screen=screen;view.message=message;}
    void loadLibrary(unsigned page,int direction) {
        show(Screen::loading,"Loading your library...");
        cloud.selectRegion(preferences.region.c_str());
        cloud.loadPage(CatalogSource::library,page,login.cloudToken(),device,direction);
        libraryLoaded=true;
        if(cloud.library().state!=CloudState::catalog)
            failure=*cloud.library().message?cloud.library().message:"Could not load your GeForce NOW library";
    }
    void loadPlan(std::uint64_t now) {
        Subscription plan;
        if(cloud.fetchSubscription(login.cloudToken(),device,login.userId(),plan)) {
            const bool first=!limits.plan.loaded;limits.plan=plan;planDue=now+600000000;
            if(first){char note[128];const auto most=subscriptionMaximum(plan);std::snprintf(note,sizeof(note),"PLAN tier=%s most=%dx%d@%d profiles=%u%s 1440p120=%d",plan.tier,most.width,most.height,most.fps,plan.profileCount,
                plan.profileCount==Subscription::maxProfiles?" (list cut)":"",subscriptionAllows(plan,2560,1440,120));opennow_media_note(note);}
        } else planDue=now+60000000;
    }
    bool record() {
        const auto& s=cloud.session();if(!*s.id)return false;
        SessionRecord r;std::snprintf(r.id,sizeof(r.id),"%s",s.id);std::snprintf(r.control,sizeof(r.control),"%s",cloud.controlBase());
        return secureStore::write(opennow_storage_file("session.bin"),&r,sizeof(r));
    }
    // Ends the session this app owns. False keeps the record, and the worker retries.
    bool endSession() {
        http.cancelled=false;const bool had=*cloud.session().id;
        if(had&&!cloud.stop(login.cloudToken(),device)) {
            opennow_media_note("SESSION end failed; will retry");cleanupPending=true;nextCleanup=opennow_clock_us()+10000000;return false;
        }
        secureStore::remove(opennow_storage_file("session.bin"));
        if(had)opennow_media_note("SESSION ended");
        recorded=cleanupPending=false;return true;
    }
    void endLeftover() {
        std::vector<unsigned char> bytes;SessionRecord r;
        if(!secureStore::read(opennow_storage_file("session.bin"),bytes,sizeof(r)))return;
        if(bytes.size()!=sizeof(r)){secureStore::remove(opennow_storage_file("session.bin"));return;}
        std::memcpy(&r,bytes.data(),sizeof(r));
        if(std::memcmp(r.magic,"ONSESS1",8)||!std::memchr(r.id,0,sizeof(r.id))||!std::memchr(r.control,0,sizeof(r.control))||
           !cloud.adoptSession(r.id,r.control)){secureStore::remove(opennow_storage_file("session.bin"));return;}
        opennow_media_note("SESSION ending one left by an earlier run");
        show(Screen::loading,"Ending the cloud session left running last time...");
        endSession();
    }
    void handle(const Command& c) {
        const auto now=opennow_clock_us()/1000000;
        const bool authenticated=login.view().state==State::authenticated,idle=!*cloud.session().id;
        switch(c.kind) {
        case Kind::signIn:if(!authenticated)login.begin(device,now);break;
        case Kind::signOut:
            stream.stop();
            if(!endSession()){failure="Could not end the cloud session, so you are still signed in. Try again";return;}
            login.cancel();cloud.reset();libraryLoaded=false;limits.plan={};planDue=0;failure.clear();break;
        case Kind::launch:
            if(authenticated&&idle&&failure.empty()&&c.value>=0&&static_cast<unsigned>(c.value)<cloud.library().count) {
                show(Screen::launching,"Starting...");
                {std::lock_guard g(lock);view.title=cloud.library().games[c.value].title;}
                // The saved choice stays as it is; only what NVIDIA is asked for is brought within the limits.
                Preferences use=preferences;constrain(use,limits);
                char note[128];std::snprintf(note,sizeof(note),"LAUNCH requested %dp%d %s %d Mb/s region=%s",use.height,use.fps,usesHevc(use)?"HEVC":"H.264",use.mbps,use.region.empty()?"auto":"manual");
                opennow_media_note(note);cloud.selectRegion(use.region.c_str());
                cloud.launchEntry(CatalogSource::library,static_cast<unsigned>(c.value),login.cloudToken(),device,now,streamSettings(use),2);
            }
            break;
        case Kind::page:
            if(authenticated&&idle&&failure.empty()) {
                const auto& l=cloud.library();
                if(c.value>0?l.hasNext:l.page>0)loadLibrary(c.value>0?l.page+1:l.page-1,c.value);
            }
            break;
        case Kind::preferences: {
            Preferences next;{std::lock_guard g(lock);next=wanted;}
            if(next==preferences)break;
            preferences=next;
            if(!savePreferences(opennow_storage_file("settings.txt"),preferences))opennow_media_note("SETTINGS could not be saved");
            break;
        }
        case Kind::measure:
            if(authenticated&&idle&&failure.empty()&&(cloud.refreshRegions(login.cloudToken(),device)||cloud.network().count)) {
                const unsigned measured=cloud.measureRegions(login.cloudToken(),device);
                char note[80];std::snprintf(note,sizeof(note),"REGIONS measured %u of %u",measured,cloud.network().count);opennow_media_note(note);
            }
            publish(opennow_clock_us()); // the delays and the end of measuring appear together
            {std::lock_guard g(lock);view.measuring=false;}
            break;
        case Kind::back:
            failure.clear();stream.stop();
            if(!idle&&!endSession()){failure="Could not end the cloud session yet. Retrying in the background";return;}
            if(cloud.recoveryRequired())cloud.reset(); // a conflict with a session this app does not own
            cloud.dismissLaunchError();
            if(cloud.library().state!=CloudState::catalog)libraryLoaded=false;
            break;
        }
    }
    void step() {
        for(;;) {
            Command c;{std::lock_guard g(lock);if(commands.empty())break;c=commands.front();commands.pop_front();}
            handle(c);
        }
        const auto now=opennow_clock_us();
        login.tickAsync(now/1000000,Http::request,&refreshHttp);
        if(login.view().state==State::authenticated) {
            if(!libraryLoaded){if(!*cloud.session().id)endLeftover();if(!cleanupPending)loadLibrary(0,1);}
            else if(cleanupPending&&now>=nextCleanup&&!stream.active()&&endSession())failure.clear();
            if(libraryLoaded&&!*cloud.session().id&&now>=planDue)loadPlan(now);
            cloud.tick(login.cloudToken(),device,now/1000000);
            if(*cloud.session().id&&!recorded&&!cleanupPending) {
                recorded=true;
                if(!record()){opennow_media_note("SESSION record failed; ending it");failure="Could not save the session record, so the game was not started";endSession();}
            }
            const auto& v=cloud.view();
            if(failure.empty()&&!cleanupPending) {
                if(v.adsRequired) {
                    failure="Your plan's queue requires watching ads, which this test app cannot play";endSession();
                } else if(v.state==CloudState::failed&&(v.launchError||*cloud.session().id)) {
                    failure=v.message;opennow_media_note(("LAUNCH failed: "+failure).c_str());
                    if(*cloud.session().id)endSession();
                } else if(v.state==CloudState::ready&&!stream.active()) {
                    const auto& s=cloud.session().settings;char note[128];
                    std::snprintf(note,sizeof(note),"STREAM accepted %dx%d@%d codec=%d %d kbps",s.width,s.height,s.fps,static_cast<int>(s.codec()),s.bitrate_kbps);
                    opennow_media_note(note);
                    lastFrames=lastBytes=lastShown=0;stats.clear();nextStats=now+1000000;
                    if(!stream.start(cloud.session(),device)){failure=stream.status();stream.stop();endSession();}
                }
            }
        }
        if(stream.active()) {
            GamepadState state;{std::lock_guard g(lock);state=pad;}
            stream.input(state,now);stream.tick(now);
            Rumble r;if(stream.takeRumble(r)){std::lock_guard g(lock);rumble=r;}
        }
        if(stream.failed()) {
            failure=stream.status();opennow_media_note(("STREAM ended: "+failure).c_str());
            stream.stop();endSession();
        }
        publish(now);
    }
    void publish(std::uint64_t now) {
        if(stream.active()&&now>=nextStats) {
            const unsigned f=media.frames,b=media.videoBytes,p=media.presented;const double seconds=(now-nextStats+1000000)/1e6;
            char text[224];std::snprintf(text,sizeof(text),"%dx%d  decoded %.0f fps  shown %.0f fps  %.1f Mb/s  decode %.1f ms  drops %u  resets %u  audio underruns %u",
                media.decodedWidth.load(),media.decodedHeight.load(),(f-lastFrames)/seconds,(p-lastShown)/seconds,(b-lastBytes)*8/1e6/seconds,
                media.decodeUs/1000.0,media.queueDrops.load(),media.recoveryResets.load(),media.audioUnderruns.load());
            stats=text;lastFrames=f;lastBytes=b;lastShown=p;nextStats=now+1000000;opennow_media_note(("STATS "+stats).c_str());
        }
        const auto& l=login.view();const auto& c=cloud.view();
        std::lock_guard g(lock);
        view.signedIn=l.state==State::authenticated;view.inputReady=stream.inputReady();view.stats=stats;view.queuePosition=c.queuePosition;
        if(!view.signedIn) {
            const bool waiting=l.state==State::waiting;
            view.screen=l.state==State::requesting?Screen::starting:Screen::signIn;view.message=l.message;
            view.code=waiting?l.code:"";view.url=waiting?l.url:"";view.qrUrl=waiting?l.qrUrl:"";view.expiresIn=waiting?l.expiresIn:0;
            view.games.clear();return;
        }
        view.code.clear();view.url.clear();view.qrUrl.clear();
        view.limits=limits;view.streamHeight=cloud.session().settings.height;view.streamFps=cloud.session().settings.fps;
        const auto& network=cloud.network();view.regions.resize(network.count);
        for(unsigned i=0;i<network.count;++i)view.regions[i]={network.names[i],network.latencyMs[i]};
        if(!failure.empty()){view.screen=Screen::error;view.message=failure;return;}
        if(cleanupPending){view.screen=Screen::loading;view.message="Ending the previous cloud session...";return;}
        if(stream.active()){view.screen=media.frames?Screen::streaming:Screen::launching;view.message=stream.status();return;}
        if(*cloud.session().id||c.state==CloudState::starting||c.state==CloudState::queued){view.screen=Screen::launching;view.message=c.message;return;}
        const auto& lib=cloud.library();
        if(lib.state!=CloudState::catalog){view.screen=Screen::loading;view.message=lib.message;return;}
        view.screen=Screen::library;view.message=lib.count?"":"No games in this library. Add one on play.geforcenow.com first";
        view.page=lib.page;view.hasNext=lib.hasNext;
        view.games.resize(lib.count);
        for(unsigned i=0;i<lib.count;++i)view.games[i]={lib.games[i].title,lib.games[i].store};
    }
    void run() {
        const auto id=newDeviceId();
        if(id.empty()||!http.ready()||!refreshHttp.ready()){show(Screen::error,"Could not start secure networking");return;}
        std::memcpy(device,id.c_str(),sizeof(device));
        login.restore(device,opennow_clock_us()/1000000);
        while(!quit) {
            step();
            if(!stream.active())std::this_thread::sleep_for(std::chrono::milliseconds(10)); // the stream paces itself
        }
        refreshHttp.cancelled=true;login.finishAsync(opennow_clock_us()/1000000);
        stream.stop();
        if(*cloud.session().id)endSession();
    }
};
App::App(VideoSink& v,AudioSink& a,const Device& d):worker_(std::make_unique<Worker>(v,a,d)) {}
App::~App() {shutdown();}
void App::start() {worker_->thread=std::thread([w=worker_.get()]{w->run();});}
Snapshot App::snapshot() const {std::lock_guard g(worker_->lock);return worker_->view;}
void App::signIn() {worker_->post(Worker::Kind::signIn);}
void App::signOut() {worker_->post(Worker::Kind::signOut);}
void App::launch(unsigned i) {worker_->post(Worker::Kind::launch,static_cast<int>(i));}
void App::page(int d) {worker_->post(Worker::Kind::page,d);}
void App::measureRegions() {
    std::lock_guard g(worker_->lock);
    if(worker_->view.measuring)return;
    worker_->view.measuring=true; // from the request, not from when the worker gets to it
    worker_->commands.push_back({Worker::Kind::measure,0});
}
void App::setPreferences(const Preferences& p) {
    std::lock_guard g(worker_->lock);auto& w=*worker_;
    w.view.preferences=w.wanted=p; // shown at once, saved by the worker
    if(w.commands.empty()||w.commands.back().kind!=Worker::Kind::preferences)w.commands.push_back({Worker::Kind::preferences,0});
}
void App::back() {worker_->post(Worker::Kind::back);}
void App::input(const GamepadState& s) noexcept {std::lock_guard g(worker_->lock);worker_->pad=s;}
std::optional<Rumble> App::takeRumble() {std::lock_guard g(worker_->lock);auto r=worker_->rumble;worker_->rumble.reset();return r;}
Media& App::media() noexcept {return worker_->media;}
void App::shutdown() noexcept {
    if(!worker_||!worker_->thread.joinable())return;
    worker_->quit=true;worker_->http.cancelled=true;worker_->thread.join();
}
}
