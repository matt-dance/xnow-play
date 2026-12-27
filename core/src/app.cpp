// SPDX-License-Identifier: GPL-3.0-or-later
#include "app.hpp"
#include "http.hpp"
#include "native_transport.hpp"
#include "platform.h"
#include "random.hpp"
#include "secure_store.hpp"
#include "stream/stream.hpp"
#include "vendor/cJSON.h"
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <sstream>
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif
namespace opennow {
namespace {
// Cross-platform event used to wake Stream::wait() immediately on controller input or commands.
class WakeSignal {
public:
    WakeSignal() noexcept {
#ifdef _WIN32
        event_ = CreateEventExW(nullptr, nullptr, 0, EVENT_MODIFY_STATE | SYNCHRONIZE);
#else
        if (pipe(fds_) == 0) {
            for (int fd : fds_) {
                const int flags = fcntl(fd, F_GETFL, 0);
                if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
                const int clo = fcntl(fd, F_GETFD, 0);
                if (clo >= 0) fcntl(fd, F_SETFD, clo | FD_CLOEXEC);
            }
        }
#endif
    }
    ~WakeSignal() noexcept {
#ifdef _WIN32
        if (event_) CloseHandle(event_);
#else
        for (int fd : fds_) if (fd >= 0) close(fd);
#endif
    }
    WakeSignal(const WakeSignal&) = delete;
    WakeSignal& operator=(const WakeSignal&) = delete;
    void signal() noexcept {
#ifdef _WIN32
        if (event_) SetEvent(event_);
#else
        if (fds_[1] >= 0) { const char b = 1; (void)write(fds_[1], &b, 1); }
#endif
    }
    void consume() noexcept {
#ifdef _WIN32
        if (event_) ResetEvent(event_);
#else
        if (fds_[0] >= 0) { char buf[64]; while (read(fds_[0], buf, sizeof(buf)) > 0) {} }
#endif
    }
    void* handle() noexcept {
#ifdef _WIN32
        return event_;
#else
        return fds_[0] >= 0 ? &fds_[0] : nullptr;
#endif
    }
private:
#ifdef _WIN32
    HANDLE event_ = nullptr;
#else
    int fds_[2] = {-1, -1};
#endif
};
// The cloud session this app started. Written once it exists and removed once NVIDIA confirms it
// ended, so a crash or a failed DELETE is cleaned up on the next start instead of using play time.
struct SessionRecord {char magic[8]="ONSESS2",id[128]{},control[512]{},owner[1024]{};};
std::string newDeviceId() {
    unsigned char r[16];if(!randomBytes(r,sizeof(r)))return {};
    r[6]=(r[6]&15)|64;r[8]=(r[8]&63)|128;
    char id[37];std::snprintf(id,sizeof(id),"%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
        r[0],r[1],r[2],r[3],r[4],r[5],r[6],r[7],r[8],r[9],r[10],r[11],r[12],r[13],r[14],r[15]);
    return id;
}
}
constexpr const char* timeUp="GeForce NOW ended the session because its time was up, or because nobody was playing";
constexpr const char* connectionLost="The connection to the game was lost. Check your network, then start the game again";
constexpr const char* queueAds="Your plan's queue plays ads, which this app cannot show. Start the game in the official GeForce NOW app instead";
struct App::Worker {
    enum class Kind {signIn,signOut,launch,favorite,page,catalogMode,search,refresh,back,preferences,device,measure};
    struct Command {Kind kind;int value=0;std::string text;LibraryItem item;unsigned storeIndex=0;};
    static bool isCatalog(const Command& c) noexcept {return c.kind==Kind::page||c.kind==Kind::catalogMode||c.kind==Kind::search||c.kind==Kind::refresh;}
    static bool replacesCatalog(const Command& c) noexcept {return c.kind==Kind::launch||(isCatalog(c)&&c.kind!=Kind::page);}
    static bool isTransition(const Command& c) noexcept {return c.kind==Kind::launch||c.kind==Kind::back;}
    static bool matchesGame(const Game& g,const std::string& title,const std::string& store,bool owned) noexcept {
        return title==g.title&&store==g.store&&owned==g.owned;
    }
    struct SuspendedSession {
        bool active=false,native=false;
        std::string id,control;
        Game game{};
        StreamSettings settings{};
    };
    Worker(VideoSink& v,AudioSink& a,const Device& d,Services services):services_(services),media(v,a),stream(media),
        login(request(),context(http),opennow_storage_file("account.bin")),
        cloud(request(),context(http),services.request?nullptr:Http::allowCloudEndpoint) {
        limits.device=d;wantedDevice=d;preferences=loadPreferences(opennow_storage_file("settings.txt"),limits);
        view.preferences=wanted=preferences;view.limits=limits;
    }
    Services services_;
    Request request() const {return services_.request?services_.request:Http::request;}
    void* context(Http& transport) const {return services_.request?services_.context:&transport;}
    std::uint64_t clockUs() const {return services_.clockUs?services_.clockUs(services_.context):opennow_clock_us();}
    Http http,refreshHttp;
    Media media;Stream stream;Login login;Cloud cloud;
    char device[37]{};
    std::thread thread;std::atomic_bool quit{false},suspending{false},parked{false};
    WakeSignal wake;
    mutable std::mutex lock; // guards the fields down to `gamesShown`
    std::condition_variable wakeCv,parkCv;
    Snapshot view;Preferences wanted;Device wantedDevice;std::deque<Command> commands;GamepadState pad;std::optional<Rumble> rumble;
    bool interruptible=false;                                  // http is loading something the user may navigate away from
    static constexpr std::uint64_t noGames=UINT64_MAX;std::uint64_t gamesShown=noGames; // which catalog page view.games holds
    // Worker thread only.
    Preferences preferences;Limits limits;std::uint64_t planDue=0;
    std::string failure,catalogError;int shownFps=-1;double receivedMbps=-1;
    bool libraryLoaded=false,browseLoaded=false,searchLoaded=false,favoritesLoaded=false,cleanupPending=false;
    CatalogMode catalogMode=CatalogMode::library;
    std::string searchQuery;
    std::vector<LibraryItem> favorites;std::uint64_t favoritesRevision=1;
    std::string recordedId,recordedControl;bool nativeSeat=false;
    SuspendedSession suspended;
    std::vector<StreamSettings> nativeFailed; // modes that fell back since the app started
    std::uint64_t nextStats=0,nextCleanup=0;unsigned lastFrames=0,lastBytes=0,lastShown=0,lastInputs=0;std::string stats;

    void post(Kind kind,int value=0,std::string text={}) {
        {std::lock_guard g(lock);commands.push_back({kind,value,std::move(text)});}
        wake.signal();wakeCv.notify_one();
    }
    void show(Screen screen,const char* message) {std::lock_guard g(lock);view.screen=screen;view.message=message;}
    // Runs requests that a newer command may cancel. The newer command is already queued when that happens.
    template<class F> bool interruptibly(F&& requests) {
        {std::lock_guard g(lock);http.cancelled=quit||std::any_of(commands.begin(),commands.end(),replacesCatalog);interruptible=true;}
        requests();
        std::lock_guard g(lock);
        interruptible=false;const bool finished=!http.cancelled;
        if(!quit)http.cancelled=false;
        return finished;
    }
    // Drops catalog work the user has already moved on from. Call with the lock held.
    void supersede() {
        std::erase_if(commands,isCatalog);
        if(interruptible)http.cancelled=true;
    }
    // Call with the lock held.
    void showCatalogLoading() {
        view.catalogLoading=true;view.catalogFailed=false;view.message.clear();view.games.clear();gamesShown=noGames;
    }
    CatalogSource activeSource() const noexcept {
        return catalogMode==CatalogMode::library?CatalogSource::library:catalogMode==CatalogMode::search?CatalogSource::search:CatalogSource::browse;
    }
    const CloudView& activeCatalog() const noexcept {
        return catalogMode==CatalogMode::library?cloud.library():catalogMode==CatalogMode::search?cloud.searchView():cloud.view();
    }
    bool isFavorite(const std::string& title) const noexcept {
        return std::any_of(favorites.begin(),favorites.end(),[&](const LibraryItem& f){return f.title==title;});
    }
    void loadFavorites() {
        favoritesLoaded=true;favorites.clear();
        const char* path=opennow_storage_file("favorites.json");
        std::ifstream file(path);if(!file)return;
        std::ostringstream ss;ss<<file.rdbuf();const std::string text=ss.str();
        if(text.empty()||text.size()>2*1024*1024)return;
        cJSON* root=cJSON_ParseWithLengthOpts(text.c_str(),text.size()+1,nullptr,true);
        if(!cJSON_IsObject(root)){cJSON_Delete(root);return;}
        const cJSON* owner=cJSON_GetObjectItemCaseSensitive(root,"owner");
        if(cJSON_IsString(owner)&&*login.userId()&&std::strcmp(owner->valuestring,login.userId())){cJSON_Delete(root);return;}
        const cJSON* items=cJSON_GetObjectItemCaseSensitive(root,"items");
        const cJSON* it=nullptr;
        cJSON_ArrayForEach(it,items) {
            const cJSON* t=cJSON_GetObjectItemCaseSensitive(it,"title");
            if(!cJSON_IsString(t)||!*t->valuestring)continue;
            LibraryItem entry;entry.title=t->valuestring;entry.favorite=true;
            if(const auto* a=cJSON_GetObjectItemCaseSensitive(it,"art");cJSON_IsString(a))entry.art=a->valuestring;
            if(const auto* h=cJSON_GetObjectItemCaseSensitive(it,"hero");cJSON_IsString(h))entry.hero=h->valuestring;
            if(const auto* o=cJSON_GetObjectItemCaseSensitive(it,"owned");cJSON_IsBool(o))entry.owned=cJSON_IsTrue(o);
            const cJSON* st=nullptr;
            cJSON_ArrayForEach(st,cJSON_GetObjectItemCaseSensitive(it,"stores")) {
                const auto* sid=cJSON_GetObjectItemCaseSensitive(st,"id");
                const auto* sname=cJSON_GetObjectItemCaseSensitive(st,"store");
                if(!cJSON_IsString(sid)||!*sid->valuestring||!cJSON_IsString(sname)||!*sname->valuestring)continue;
                StoreVariant sv;sv.id=sid->valuestring;sv.store=sname->valuestring;
                if(const auto* so=cJSON_GetObjectItemCaseSensitive(st,"owned");cJSON_IsBool(so))sv.owned=cJSON_IsTrue(so);
                if(const auto* sp=cJSON_GetObjectItemCaseSensitive(st,"persist");cJSON_IsBool(sp))sv.supportsPersistence=cJSON_IsTrue(sp);
                entry.stores.push_back(std::move(sv));
            }
            if(!entry.stores.empty()){entry.store=entry.stores.front().store;favorites.push_back(std::move(entry));}
        }
        cJSON_Delete(root);++favoritesRevision;
    }
    void saveFavorites() noexcept try {
        cJSON* root=cJSON_CreateObject();
        cJSON_AddStringToObject(root,"owner",login.userId());
        cJSON* items=cJSON_AddArrayToObject(root,"items");
        for(const auto& f:favorites) {
            cJSON* obj=cJSON_CreateObject();
            cJSON_AddStringToObject(obj,"title",f.title.c_str());
            cJSON_AddStringToObject(obj,"art",f.art.c_str());
            cJSON_AddStringToObject(obj,"hero",f.hero.c_str());
            cJSON_AddBoolToObject(obj,"owned",f.owned);
            cJSON* stores=cJSON_AddArrayToObject(obj,"stores");
            for(const auto& s:f.stores) {
                cJSON* so=cJSON_CreateObject();
                cJSON_AddStringToObject(so,"id",s.id.c_str());
                cJSON_AddStringToObject(so,"store",s.store.c_str());
                cJSON_AddBoolToObject(so,"owned",s.owned);
                cJSON_AddBoolToObject(so,"persist",s.supportsPersistence);
                cJSON_AddItemToArray(stores,so);
            }
            cJSON_AddItemToArray(items,obj);
        }
        char* text=cJSON_PrintUnformatted(root);cJSON_Delete(root);
        if(!text)return;
        const std::string path=opennow_storage_file("favorites.json"),tmp=path+".tmp";
        {std::ofstream file(tmp,std::ios::trunc);file<<text;file.close();}
        cJSON_free(text);
        std::error_code ec;std::filesystem::rename(tmp,path,ec);
    } catch(...) {}
    void syncFavoritesFrom(const std::vector<LibraryItem>& shown) {
        bool dirty=false;
        for(auto& fav:favorites) {
            const auto it=std::find_if(shown.begin(),shown.end(),[&](const LibraryItem& g){return g.title==fav.title;});
            if(it==shown.end())continue;
            if(!it->art.empty()&&fav.art!=it->art){fav.art=it->art;dirty=true;}
            if(!it->hero.empty()&&fav.hero!=it->hero){fav.hero=it->hero;dirty=true;}
            if(it->owned&&!fav.owned){fav.owned=true;dirty=true;}
            for(const auto& sv:it->stores) {
                if(sv.id.empty())continue;
                auto match=std::find_if(fav.stores.begin(),fav.stores.end(),[&](const StoreVariant& e){return e.store==sv.store;});
                if(match==fav.stores.end()){fav.stores.push_back(sv);dirty=true;}
                else if(match->id!=sv.id||(sv.owned&&!match->owned)||match->supportsPersistence!=sv.supportsPersistence) {
                    match->id=sv.id;match->owned=match->owned||sv.owned;match->supportsPersistence=sv.supportsPersistence;dirty=true;
                }
            }
            std::stable_sort(fav.stores.begin(),fav.stores.end(),[](const StoreVariant& a,const StoreVariant& b){return a.owned&&!b.owned;});
            if(!fav.stores.empty())fav.store=fav.stores.front().store;
        }
        if(dirty){++favoritesRevision;saveFavorites();}
    }
    static Game gameFromFavorite(const LibraryItem& item,unsigned storeIndex) {
        Game g{};
        const auto& sv=item.stores[storeIndex];
        std::snprintf(g.id,sizeof(g.id),"%s",sv.id.c_str());
        std::snprintf(g.title,sizeof(g.title),"%s",item.title.c_str());
        std::snprintf(g.store,sizeof(g.store),"%s",sv.store.c_str());
        std::snprintf(g.art,sizeof(g.art),"%s",item.art.c_str());
        std::snprintf(g.hero,sizeof(g.hero),"%s",item.hero.c_str());
        g.owned=sv.owned;g.supportsPersistence=sv.supportsPersistence;
        return g;
    }
    void finishCatalog(bool finished,const CloudView& catalog,const char* fallback) {
        catalogError.clear();
        if(finished&&catalog.state!=CloudState::catalog)catalogError=*catalog.message?catalog.message:fallback;
    }
    void loadLibrary(unsigned page,int direction) {
        if(!libraryLoaded)show(Screen::loading,"Loading your games...");
        const bool finished=interruptibly([&]{
            cloud.selectRegion(preferences.region.c_str());
            cloud.loadPage(CatalogSource::library,page,login.cloudToken(),device,direction);
        });
        libraryLoaded=true;
        finishCatalog(finished,cloud.library(),"GeForce NOW did not return your library");
    }
    void loadBrowse(unsigned page,int direction) {
        const bool finished=interruptibly([&]{
            cloud.selectRegion(preferences.region.c_str());
            if(!browseLoaded&&page==0)cloud.load(login.cloudToken(),device,"",false);
            else cloud.loadPage(CatalogSource::browse,page,login.cloudToken(),device,direction);
        });
        browseLoaded=true;
        finishCatalog(finished,cloud.view(),"GeForce NOW did not return its catalog");
    }
    void runSearch(const std::string& query) {
        searchQuery=query;catalogMode=CatalogMode::search;catalogError.clear();
        searchLoaded=false;
        if(query.empty())return;
        const bool finished=interruptibly([&]{
            cloud.selectRegion(preferences.region.c_str());
            cloud.search(login.cloudToken(),device,query.c_str());
        });
        searchLoaded=true;
        finishCatalog(finished,cloud.searchView(),"GeForce NOW did not answer the search");
    }
    void loadSearchPage(unsigned page,int direction) {
        const bool finished=interruptibly([&]{
            cloud.selectRegion(preferences.region.c_str());
            cloud.loadPage(CatalogSource::search,page,login.cloudToken(),device,direction);
        });
        searchLoaded=true;
        finishCatalog(finished,cloud.searchView(),"GeForce NOW did not answer the search");
    }
    void loadPlan(std::uint64_t now) {
        Subscription plan;
        if(cloud.fetchSubscription(login.cloudToken(),device,login.userId(),plan)) {
            const bool first=!limits.plan.loaded;limits.plan=plan;planDue=now+600000000;
            if(first){char note[128];const auto most=subscriptionMaximum(plan);std::snprintf(note,sizeof(note),"PLAN most=%dx%d@%d profiles=%u%s 1440p120=%d",most.width,most.height,most.fps,plan.profileCount,
                plan.profileCount==Subscription::maxProfiles?" (list cut)":"",subscriptionAllows(plan,2560,1440,120));opennow_media_note(note);}
        } else planDue=now+60000000;
    }
    bool record() {
        const auto& s=cloud.session();if(!*s.id)return false;
        SessionRecord r;std::snprintf(r.id,sizeof(r.id),"%s",s.id);std::snprintf(r.control,sizeof(r.control),"%s",cloud.controlBase());
        std::snprintf(r.owner,sizeof(r.owner),"%s",login.userId());
        if(nativeSeat)std::memcpy(r.magic,"ONSESS3",8);
        if(!secureStore::write(opennow_storage_file("session.bin"),&r,sizeof(r)))return false;
        recordedId=r.id;recordedControl=r.control;
        return true;
    }
    void forgetRecord() {
        if(!secureStore::remove(opennow_storage_file("session.bin")))opennow_media_note("SESSION could not remove record");
        recordedId.clear();recordedControl.clear();cleanupPending=nativeSeat=false;
    }
    // NVIDIA ties a session to the client identity that created it.
    Request seatTransport() const {return nativeSeat&&!services_.request?Http::requestNative:nullptr;}
    // Ends the session this app owns. False keeps the record, and the worker retries.
    bool endSession() {
        http.cancelled=false;const bool had=*cloud.session().id;
        if(had&&!cloud.stop(login.cloudToken(),device,seatTransport())) {
            opennow_media_note("SESSION end failed; will retry");cleanupPending=true;nextCleanup=clockUs()+10000000;return false;
        }
        if(had){forgetRecord();opennow_media_note("SESSION ended");}
        return true;
    }
    // A stream also ends when the user quits the game inside it, which is not an error. When the way it ended
    // does not tell, NVIDIA knows whether the session is over. It may need a moment to notice.
    bool gameOver() {
        if(!stream.pictureSeen())return false;
        return stream.closedByServer()||sessionOver();
    }
    bool sessionOver() {
        for(int tries=0;tries<4&&!quit;++tries) {
            if(tries) {
                std::unique_lock g(lock);wakeCv.wait_for(g,services_.clockUs?std::chrono::milliseconds(1):std::chrono::milliseconds(1000),[this]{return quit.load();});
            }
            const auto check=cloud.checkSession(login.cloudToken(),device,seatTransport());
            if(check!=SessionCheck::running)return check==SessionCheck::over;
        }
        return false;
    }
    void finishStream() {
        const std::string status=stream.status();const bool seen=stream.pictureSeen(),timeRanOut=stream.timeRanOut();
        show(Screen::ending,"Returning to your games...");
        const bool over=gameOver();stream.stop();
        if(over&&timeRanOut)failure=timeUp;
        else if(!over)failure=seen?connectionLost:"Could not connect to the game ("+status+")";
        opennow_media_note(over?"GAME over":"GAME connection lost");
        endSession();
    }
    void endLeftover() {
        std::vector<unsigned char> bytes;SessionRecord r;
        if(!secureStore::read(opennow_storage_file("session.bin"),bytes,sizeof(r)))return;
        // Build 8 has the same prefix, without an owner field.
        const bool legacy=bytes.size()==offsetof(SessionRecord,owner)&&!std::memcmp(bytes.data(),"ONSESS1",8);
        const bool native=bytes.size()==sizeof(r)&&!std::memcmp(bytes.data(),"ONSESS3",8);
        if(!native&&!legacy&&(bytes.size()!=sizeof(r)||std::memcmp(bytes.data(),"ONSESS2",8))){forgetRecord();return;}
        std::memcpy(&r,bytes.data(),bytes.size());
        if(!legacy&&(!std::memchr(r.owner,0,sizeof(r.owner))||std::strcmp(r.owner,login.userId())))return;
        if(!std::memchr(r.id,0,sizeof(r.id))||!std::memchr(r.control,0,sizeof(r.control))||
           !cloud.adoptSession(r.id,r.control)){secureStore::remove(opennow_storage_file("session.bin"));return;}
        nativeSeat=native;
        opennow_media_note("SESSION ending one left by an earlier run");
        show(Screen::loading,"Ending the game left running last time...");
        endSession();
    }
    void resetAccount() {
        // A rejected refresh can sign us out without a signOut command. Keep any saved
        // session for its owner to clean up after re-authenticating.
        nativeSeat=false;suspended={};stream.stop();cloud.reset();http.clearCloudOrigins();
        libraryLoaded=browseLoaded=searchLoaded=favoritesLoaded=cleanupPending=false;
        favorites.clear();++favoritesRevision;
        catalogMode=CatalogMode::library;searchQuery.clear();
        recordedId.clear();recordedControl.clear();
        limits.plan={};planDue=0;failure.clear();catalogError.clear();stats.clear();shownFps=-1;receivedMbps=-1;
        std::lock_guard g(lock);
        pad={};rumble.reset();view={};gamesShown=noGames;view.limits=limits;view.preferences=wanted;
    }
    // NVST pumps both sockets synchronously on this worker. The UI keeps ownership of
    // input and the displayed preferences. Service the same cancellation and refresh
    // paths while waiting for a rig, during the RTSP handshake and during playback.
    bool nativeCancelled() {
        if(suspending.load(std::memory_order_acquire))return true;
        std::lock_guard g(lock);
        return quit||std::any_of(commands.begin(),commands.end(),[](const Command& c){
            return c.kind==Kind::back||c.kind==Kind::signOut;
        });
    }
    // Trying again would cost NVIDIA a second game start on every launch.
    bool nativeFailedBefore(const StreamSettings& s) const {
        return s.engine==StreamEngine::automatic&&std::any_of(nativeFailed.begin(),nativeFailed.end(),[&](const StreamSettings& f){
            return f.height==s.height&&f.fps==s.fps&&f.mode==s.mode;
        });
    }
    // Runs or resumes a native NVST session. Returns true only on an initial launch that should fall back to WebRTC.
    bool runNativeSession(Game game,const StreamSettings& settings,const std::string* resumeId=nullptr,const std::string* resumeControl=nullptr) {
        const bool resuming=resumeId&&!resumeId->empty()&&resumeControl&&!resumeControl->empty();
        const bool fallback=!resuming&&settings.engine==StreamEngine::automatic;
        classic::ProbeTarget target;const char* why=nullptr;
        if(!classic::targetFor(settings,target,why)){if(!fallback)failure=why;return fallback;}
        target.persistGameSettings=settings.persist_game_settings&&game.supportsPersistence;
        char origin[512]{};
        if(!resuming) {
            if(!cloud.allocationOrigin(login.cloudToken(),device,origin,sizeof(origin))){failure=cloud.allocationError();return false;}
        }
        if(nativeCancelled())return false;
        classic::Environment env;
        NativeTransport transport(media,settings,wake.handle(),[](void* p){static_cast<WakeSignal*>(p)->consume();},&wake);
        transport.attach(env);
        // The upstream debug callback includes network addresses. Log only selected metrics here.
        env.request=services_.request?services_.request:Http::requestNative;
        env.context=context(http);env.trust=services_.request?nullptr:Http::allowCloudEndpoint;
        env.cancelContext=env.sleepContext=env.progressContext=this;
        if(services_.clockUs)env.pollIntervalMs=1;
        // A queue can outlast the sign-in token, so keep it fresh between polls as well.
        env.cancelled=[](void* p){
            auto& w=*static_cast<Worker*>(p);
            w.login.tickAsync(w.clockUs()/1000000,w.request(),w.context(w.refreshHttp));
            return w.nativeCancelled()||w.login.view().state!=State::authenticated;
        };
        env.sleep=[](void* p,unsigned ms){
            auto& w=*static_cast<Worker*>(p);
            std::unique_lock g(w.lock);
            w.wakeCv.wait_for(g,std::chrono::milliseconds(ms),[&]{return w.quit||w.suspending.load(std::memory_order_acquire)||std::any_of(w.commands.begin(),w.commands.end(),isTransition);});
        };
        struct Seat {Worker& w;bool fallback,over=false;Game game;StreamSettings settings;} seat{*this,fallback,false,game,settings};
        env.seatContext=&seat;
        env.record=[](void* p,const char* id,const char* base) {
            auto& w=static_cast<Seat*>(p)->w;
            if(!w.cloud.adoptSession(id,base))return false;
            w.nativeSeat=true;
            return w.record();
        };
        env.release=[](void* p,const classic::Result& r) {
            auto& s=*static_cast<Seat*>(p);auto& w=s.w;
            if(w.suspending.load(std::memory_order_acquire)&&!w.recordedId.empty()) {
                opennow_media_note("SESSION pausing native stream for background (keeping cloud seat alive)");
                w.suspended={true,true,w.recordedId,w.recordedControl,s.game,s.settings};
                return false; // keep the seat running on NVIDIA while suspended
            }
            {
                std::lock_guard g(w.lock);
                if(s.fallback&&r.mayFallBackOnceReleased()&&w.view.screen==Screen::launching){w.view.message="Trying another connection...";w.view.queuePosition=-1;}
                else {w.view.screen=Screen::ending;w.view.message="Returning to your games...";}
            }
            // Quitting the game from its own menu can look like a lost connection. Ask before the session goes.
            if(r.pictureShown()&&!r.userQuit&&!r.serverEnded)s.over=w.sessionOver();
            return w.nativeSeat&&w.endSession();
        };
        env.stage=[](void* p,const classic::SeatProgress& stage) {
            auto& w=*static_cast<Worker*>(p);std::lock_guard g(w.lock);
            if(w.view.screen!=Screen::launching)return;
            w.view.queuePosition=stage.queuePosition;
            w.view.message=stage.stage==classic::Stage::connecting?"Connecting to the native stream...":stage.updating?"GeForce NOW is updating the game...":"Preparing your game...";
        };
        struct Play {
            Worker& w;NativeTransport& transport;
            GamepadState last{};std::uint64_t sent=0,refresh=0;
            bool seen=false,streaming=false;unsigned inputs=0;
        } play{*this,transport};
        auto& hooks=env.session;hooks.context=&play;
        hooks.stopRequested=[](void* p){
            auto& a=*static_cast<Play*>(p);auto& w=a.w;
            if(w.nativeCancelled())return true;
            const auto now=w.clockUs();
            if(now>=a.refresh){
                a.refresh=now+1000000;
                w.login.tickAsync(now/1000000,w.request(),w.context(w.refreshHttp));
                if(w.login.view().state!=State::authenticated)return true;
            }
            if(!a.streaming&&a.transport.started()&&w.media.frames) {
                const auto& s=a.transport.accepted();
                std::lock_guard g(w.lock);
                if(w.view.screen!=Screen::launching)return true;
                w.view.screen=Screen::streaming;w.view.streamHeight=s.height;w.view.streamFps=s.fps;w.view.streamHdr=s.hdr();w.view.hdrActive=w.media.actualHdr.load();
                w.view.games.clear();w.gamesShown=noGames;w.view.shownFps=-1;w.view.receivedMbps=-1;
                a.streaming=true;
                char line[96];std::snprintf(line,sizeof(line),"STREAM accepted %dx%d@%d%s NVST",s.width,s.height,s.fps,s.hdr()?" HDR":"");
                opennow_media_note(line);
            } else if(a.streaming) {
                const bool hdrNow=w.media.actualHdr.load();
                std::lock_guard g(w.lock);
                w.view.hdrActive=hdrNow;
            }
            return false;
        };
        hooks.inputReady=[](void* p,bool ready){
            auto& w=static_cast<Play*>(p)->w;std::lock_guard g(w.lock);w.view.inputReady=ready;
        };
        hooks.collectInput=[](void* p,std::uint64_t stamp,bool final,std::vector<wire::Bytes>& packets){
            auto& a=*static_cast<Play*>(p);GamepadState pad;
            if(!final){std::lock_guard g(a.w.lock);pad=a.w.pad;}
            const bool immediate=final||!a.seen||pad.buttons!=a.last.buttons||pad.triggers!=a.last.triggers||
                pad.connected!=a.last.connected||(pad.neutral()&~a.last.neutral());
            if(!immediate&&stamp-a.sent<(pad==a.last?16000u:4000u))return;
            packets.push_back(wire::gamepad(pad,3,stamp));
            a.last=pad;a.sent=stamp;a.seen=true;++a.inputs;
        };
        hooks.control=[](void* p,const std::uint8_t* data,std::size_t n){
            if(auto r=wire::decodeRumble(data,n)[0]){
                auto& w=static_cast<Play*>(p)->w;std::lock_guard g(w.lock);w.rumble=r;
            }
        };
        hooks.stats=[](void* p,const classic::stream::LiveStats& s){
            auto& a=*static_cast<Play*>(p);auto& w=a.w;
            const unsigned q=w.media.queueUs,d=w.media.decodeUs,r=w.media.renderUs;
            char line[240];
            std::snprintf(line,sizeof(line),"NVST %ux%u recv %.0f dec %.0f out %.0f fps %.1f Mb/s net %d ms queue %.1f decode %.1f render %.1f ms lost %llu input %u",
                s.width,s.height,s.receivedFps,s.decodedFps,s.presentedFps,s.kbps/1000.,s.rttMs,q/1000.,d/1000.,r/1000.,s.lostFrames,a.inputs);
            opennow_media_note(line);
            std::lock_guard g(w.lock);
            w.view.rttMs=s.rttMs;w.view.shownFps=static_cast<int>(s.presentedFps+.5);w.view.receivedMbps=s.kbps/1000.;
            w.view.queueUs=q;w.view.decodeUs=d;w.view.renderUs=r;w.view.hdrActive=w.media.actualHdr.load();w.view.stats=line;
        };
        opennow_media_note(resuming?"NVST resuming native session":"NVST starting native session");
        const auto result=resuming
            ?classic::resume(env,resumeControl->c_str(),cloud.keyboardLayout(),login.cloudToken(),device,resumeId->c_str(),game,target)
            :classic::run(env,origin,cloud.keyboardLayout(),login.cloudToken(),device,game,target);
        char line[180];std::snprintf(line,sizeof(line),"NVST status=%d RTSP=%d/%d/%d/%d/%d frames=%llu presented=%u released=%d",
            result.status,result.rtspOptions,result.rtspDescribe,result.rtspSetup,result.rtspAnnounce,result.rtspPlay,
            result.frames,result.presented,result.released);
        opennow_media_note(line);
        if(suspending.load(std::memory_order_acquire))return false;
        if(login.view().state!=State::authenticated){resetAccount();return false;}
        const bool cancelled=result.userQuit||nativeCancelled();
        if(fallback&&!play.streaming&&!cancelled&&result.mayFallBack()) {
            opennow_media_note((std::string("NVST could not start, falling back to WebRTC: ")+result.reason).c_str());
            nativeFailed.push_back(settings);
            return true;
        }
        if(resuming&&result.status==7){forgetRecord();return false;}
        if(result.seatHeld())failure="Could not end the cloud session. Retrying cleanup.";
        else if(result.conflict)failure="Another cloud session is active. End it on the other device first.";
        else if(result.notEntitled)failure="GeForce NOW did not grant access to this store version.";
        else if(result.adsRequired)failure=queueAds;
        else if(cancelled)return false;
        else if(result.rateLimited)failure=rateLimitText;
        else if(result.uncertain)failure="GeForce NOW did not answer clearly, so the game was not started. Wait a minute, then try again";
        else if(!result.pictureShown())failure=resuming?"Your paused game session ended while in the background.":"Could not start the native stream. "+std::string(settings.height>1440?"Choose 1440p or lower in Settings":"Try again");
        else if(result.timeRanOut)failure=timeUp;
        else if(!result.serverEnded&&!seat.over)failure=connectionLost;
        if(result.pictureShown())opennow_media_note(result.serverEnded||seat.over?"GAME over":"GAME connection lost");
        return false;
    }
    bool launchNative(Game game,const StreamSettings& settings) {return runNativeSession(std::move(game),settings);}
    void handle(const Command& c) {
        const auto now=clockUs()/1000000;
        const bool authenticated=login.view().state==State::authenticated,idle=!*cloud.session().id;
        switch(c.kind) {
        case Kind::signIn:if(!authenticated)login.begin(device,now);break;
        case Kind::signOut:
            stream.stop();
            if(!endSession()){failure="Could not end the cloud session, so you are still signed in. Try again";return;}
            login.cancel();resetAccount();break;
        case Kind::launch:
            if(authenticated&&idle&&failure.empty()&&c.value>=0) {
                Preferences use=preferences;constrain(use,limits);
                const auto settings=streamSettings(use,limits.device);
                if(catalogMode==CatalogMode::favorites) {
                    const auto idx=static_cast<std::size_t>(c.value);
                    if(idx<favorites.size()&&favorites[idx].title==c.item.title&&c.storeIndex<favorites[idx].stores.size()) {
                        const Game g=gameFromFavorite(favorites[idx],c.storeIndex);
                        char note[144];std::snprintf(note,sizeof(note),"LAUNCH favorite %dp%d %s%s %d Mb/s region=%s",use.height,use.fps,usesHevc(use,limits.device)?"HEVC":"H.264",settings.hdr()?" HDR":"",use.mbps,use.region.empty()?"auto":"manual");
                        opennow_media_note(note);cloud.selectRegion(use.region.c_str());
                        if(settings.engine==StreamEngine::webrtc||nativeFailedBefore(settings)||launchNative(g,settings))
                            cloud.launchGame(g,login.cloudToken(),device,clockUs()/1000000,settings,2);
                    }
                    break;
                }
                const auto& catalog=activeCatalog();
                if(catalog.state==CloudState::catalog) {
                    unsigned entryIndex=static_cast<unsigned>(c.value);
                    std::string expectedStore=c.item.store;
                    bool expectedOwned=c.item.owned;
                    bool valid=!c.item.stores.empty()
                        ?(c.storeIndex<c.item.stores.size()&&(entryIndex=c.item.stores[c.storeIndex].catalogIndex,
                          expectedStore=c.item.stores[c.storeIndex].store,expectedOwned=c.item.stores[c.storeIndex].owned,true))
                        :true;
                    if(valid&&entryIndex<catalog.count&&matchesGame(catalog.games[entryIndex],c.item.title,expectedStore,expectedOwned)) {
                        char note[144];std::snprintf(note,sizeof(note),"LAUNCH requested %dp%d %s%s %d Mb/s region=%s",use.height,use.fps,usesHevc(use,limits.device)?"HEVC":"H.264",settings.hdr()?" HDR":"",use.mbps,use.region.empty()?"auto":"manual");
                        opennow_media_note(note);cloud.selectRegion(use.region.c_str());
                        if(settings.engine==StreamEngine::webrtc||nativeFailedBefore(settings)||launchNative(catalog.games[entryIndex],settings))
                            cloud.launchEntry(activeSource(),entryIndex,login.cloudToken(),device,clockUs()/1000000,settings,2);
                    }
                }
            }
            break;
        case Kind::favorite:
            if(authenticated&&!c.item.title.empty()) {
                auto it=std::find_if(favorites.begin(),favorites.end(),[&](const LibraryItem& f){return f.title==c.item.title;});
                if(it!=favorites.end()) {
                    favorites.erase(it);
                } else {
                    LibraryItem add=c.item;add.favorite=true;
                    // Fill missing store variant IDs from the active catalog when toggling from a live list.
                    if(catalogMode!=CatalogMode::favorites) {
                        const auto& cat=activeCatalog();
                        if(cat.state==CloudState::catalog) {
                            for(auto& sv:add.stores) {
                                if(sv.id.empty()&&sv.catalogIndex<cat.count&&cat.games[sv.catalogIndex].title==add.title) {
                                    sv.id=cat.games[sv.catalogIndex].id;
                                    sv.supportsPersistence=cat.games[sv.catalogIndex].supportsPersistence;
                                }
                            }
                        }
                    }
                    std::erase_if(add.stores,[](const StoreVariant& sv){return sv.id.empty();});
                    if(!add.stores.empty()){add.store=add.stores.front().store;favorites.insert(favorites.begin(),std::move(add));}
                }
                ++favoritesRevision;saveFavorites();
                std::lock_guard g(lock);gamesShown=noGames;
            }
            break;
        case Kind::page:
            if(authenticated&&idle&&failure.empty()&&catalogMode!=CatalogMode::favorites) {
                const auto& l=activeCatalog();
                if(l.state==CloudState::catalog&&(c.value>0?l.hasNext:l.page>0)) {
                    const unsigned next=c.value>0?l.page+1:l.page-1;
                    if(catalogMode==CatalogMode::library)loadLibrary(next,c.value);
                    else if(catalogMode==CatalogMode::search)loadSearchPage(next,c.value);
                    else loadBrowse(next,c.value);
                }
            }
            break;
        case Kind::catalogMode:
            if(authenticated&&idle) {
                failure.clear();
                const auto nextMode=static_cast<CatalogMode>(c.value);catalogError.clear();
                catalogMode=nextMode;
                if(catalogMode==CatalogMode::favorites) {
                    if(!favoritesLoaded)loadFavorites();
                } else if(catalogMode==CatalogMode::library) {
                    if(!libraryLoaded||cloud.library().state!=CloudState::catalog)loadLibrary(0,1);
                } else if(catalogMode==CatalogMode::browse) {
                    if(!browseLoaded||cloud.view().state!=CloudState::catalog)loadBrowse(0,1);
                } else if(catalogMode==CatalogMode::search) {
                    if(!searchQuery.empty()&&(!searchLoaded||cloud.searchView().state!=CloudState::catalog))
                        runSearch(searchQuery);
                }
            }
            break;
        case Kind::search:
            if(authenticated&&idle) {
                failure.clear();
                runSearch(c.text);
            }
            break;
        case Kind::refresh:
            if(authenticated&&idle&&failure.empty()) {
                if(catalogMode==CatalogMode::favorites){loadFavorites();}
                else if(catalogMode==CatalogMode::library)loadLibrary(cloud.library().page,1);
                else if(catalogMode==CatalogMode::browse){browseLoaded=false;loadBrowse(0,1);}
                else if(!searchQuery.empty())runSearch(searchQuery);
            }
            break;
        case Kind::preferences: {
            Preferences next;{std::lock_guard g(lock);next=wanted;}
            if(next==preferences)break;
            preferences=next;
            if(!savePreferences(opennow_storage_file("settings.txt"),preferences))opennow_media_note("SETTINGS could not be saved");
            break;
        }
        case Kind::device: {
            std::lock_guard g(lock);
            limits.device=wantedDevice;
            break;
        }
        case Kind::measure:
            if(authenticated&&idle&&failure.empty()&&(cloud.refreshRegions(login.cloudToken(),device)||cloud.network().count)) {
                unsigned measured=0;
                interruptibly([&]{measured=cloud.measureRegions(login.cloudToken(),device);});
                char note[80];std::snprintf(note,sizeof(note),"REGIONS measured %u of %u",measured,cloud.network().count);opennow_media_note(note);
            }
            publish(clockUs()); // the delays and the end of measuring appear together
            {std::lock_guard g(lock);view.measuring=false;}
            break;
        case Kind::back:
            failure.clear();suspended={};stream.stop();
            if(!idle&&!endSession()){failure="Could not end the cloud session yet. Retrying in the background";return;}
            if(cloud.recoveryRequired())cloud.reset(); // a conflict with a session this app does not own
            cloud.dismissLaunchError();
            if(cloud.library().state!=CloudState::catalog)libraryLoaded=false;
            if(catalogMode==CatalogMode::browse&&cloud.view().state!=CloudState::catalog){browseLoaded=false;loadBrowse(0,1);}
            else if(catalogMode==CatalogMode::search&&!searchQuery.empty()&&cloud.searchView().state!=CloudState::catalog)runSearch(searchQuery);
            break;
        }
    }
    bool step() {
        for(;;) {
            Command c;{std::lock_guard g(lock);if(commands.empty())break;c=commands.front();commands.pop_front();}
            handle(c);
        }
        const auto now=clockUs();
        const bool wasAuthenticated=login.view().state==State::authenticated;
        login.tickAsync(now/1000000,request(),context(refreshHttp));
        if(login.view().state==State::authenticated) {
            if(!favoritesLoaded)loadFavorites();
            if(cleanupPending&&now>=nextCleanup&&!stream.active()&&endSession())failure.clear();
            if(!libraryLoaded&&!cleanupPending){
                if(!*cloud.session().id)endLeftover();
                if(!cleanupPending)loadLibrary(0,1);
            }
            if(libraryLoaded&&!*cloud.session().id&&now>=planDue)loadPlan(now);
            cloud.tick(login.cloudToken(),device,now/1000000);
            // Polling can confirm the end of a queued session without calling stop().
            if(!*cloud.session().id&&!recordedId.empty())forgetRecord();
            if(*cloud.session().id&&!cleanupPending&&
               (recordedId!=cloud.session().id||recordedControl!=cloud.controlBase())) {
                if(!record()){opennow_media_note("SESSION record failed; ending it");failure="Could not save the session record, so the game was not started";endSession();}
            }
            const auto& v=cloud.view();
            if(failure.empty()&&!cleanupPending) {
                if(v.adsRequired) {
                    failure=queueAds;endSession();
                } else if(v.state==CloudState::failed&&(v.launchError||*cloud.session().id)) {
                    // Transport and service messages can contain addresses. Keep them out of logs.
                    failure=v.message;opennow_media_note("LAUNCH failed");
                    if(*cloud.session().id)endSession();
                } else if(v.state==CloudState::ready&&!stream.active()) {
                    const auto& s=cloud.session().settings;char note[128];
                    std::snprintf(note,sizeof(note),"STREAM accepted %dx%d@%d codec=%d %d kbps",s.width,s.height,s.fps,static_cast<int>(s.codec()),s.bitrate_kbps);
                    opennow_media_note(note);
                    lastFrames=lastBytes=lastShown=lastInputs=0;stats.clear();shownFps=-1;receivedMbps=-1;nextStats=now+1000000;
                    if(!stream.start(cloud.session(),device)){failure=stream.status();stream.stop();endSession();}
                }
            }
        } else if(wasAuthenticated)resetAccount();
        bool busy=false;
        if(stream.active()) {
            GamepadState state;{std::lock_guard g(lock);state=pad;}
            stream.input(state,now);busy=stream.tick(now);
            Rumble r;if(stream.takeRumble(r)){std::lock_guard g(lock);rumble=r;}
        }
        if(stream.failed()) {
            opennow_media_note((std::string("STREAM ended: ")+stream.status()).c_str());
            finishStream();
        }
        publish(now);
        return busy;
    }
    void publish(std::uint64_t now) {
        if(stream.active()&&now>=nextStats) {
            const unsigned f=media.frames,b=media.videoBytes,p=media.presented,in=stream.inputPackets();
            const double seconds=(now-nextStats+1000000)/1e6;
            const int rtt=stream.rttMs();
            const double qMs=media.queueUs/1000.0,dMs=media.decodeUs/1000.0,rMs=media.renderUs/1000.0;
            char net[24]="--";
            if(rtt>=0)std::snprintf(net,sizeof(net),"%d ms",rtt);
            char text[288];
            std::snprintf(text,sizeof(text),
                "%dx%d  dec %.0f  out %.0f fps  %.1f Mb/s  net %s  pipe %.1f ms (q %.1f d %.1f r %.1f)  in %.0f Hz  drops %u  aud %u",
                media.decodedWidth.load(),media.decodedHeight.load(),(f-lastFrames)/seconds,(p-lastShown)/seconds,(b-lastBytes)*8/1e6/seconds,
                net,qMs+dMs+rMs,qMs,dMs,rMs,(in-lastInputs)/seconds,media.queueDrops.load()+media.recoveryResets.load(),media.audioUnderruns.load());
            stats=text;shownFps=static_cast<int>((p-lastShown)/seconds+.5);receivedMbps=(b-lastBytes)*8/1e6/seconds;
            lastFrames=f;lastBytes=b;lastShown=p;lastInputs=in;nextStats=now+1000000;opennow_media_note(("STATS "+stats).c_str());
        }
        const auto& l=login.view();const auto& c=cloud.view();
        std::lock_guard g(lock);
        view.canSignOut=l.canSignOut;view.signedIn=l.state==State::authenticated;view.inputReady=stream.inputReady();view.stats=stats;view.queuePosition=c.queuePosition;
        view.rttMs=stream.active()?stream.rttMs():-1;
        view.queueUs=media.queueUs.load();view.decodeUs=media.decodeUs.load();view.renderUs=media.renderUs.load();
        view.shownFps=shownFps;view.receivedMbps=receivedMbps;
        // A request still waiting for this thread has already changed what the user sees. Do not flash the old state back.
        const bool catalogPending=std::any_of(commands.begin(),commands.end(),isCatalog);
        if(!catalogPending){view.catalogMode=catalogMode;view.searchQuery=searchQuery;view.catalogLoading=view.catalogFailed=false;}
        if(!view.signedIn) {
            const bool waiting=l.state==State::waiting;
            view.screen=l.state==State::requesting?Screen::starting:Screen::signIn;view.message=l.message;
            view.code=waiting?l.code:"";view.url=waiting?l.url:"";view.qrUrl=waiting?l.qrUrl:"";view.expiresIn=waiting?l.expiresIn:0;
            view.games.clear();gamesShown=noGames;view.catalogLoading=view.catalogFailed=false;return;
        }
        view.code.clear();view.url.clear();view.qrUrl.clear();
        view.limits=limits;view.streamHeight=cloud.session().settings.height;view.streamFps=cloud.session().settings.fps;
        view.streamHdr=cloud.session().settings.hdr();view.hdrActive=stream.active()&&media.actualHdr.load();
        if(!stream.active()) {
            const auto& network=cloud.network();view.regions.resize(network.count);
            for(unsigned i=0;i<network.count;++i)view.regions[i]={network.names[i],network.latencyMs[i]};
        }
        if(std::any_of(commands.begin(),commands.end(),isTransition))return;
        if(!failure.empty()){view.screen=Screen::error;view.message=failure;return;}
        if(cleanupPending){view.screen=Screen::loading;view.message="Ending the previous game...";return;}
        if(stream.active()){view.games.clear();gamesShown=noGames;view.screen=media.frames?Screen::streaming:Screen::launching;view.message=stream.status();return;}
        if(*cloud.session().id||c.state==CloudState::starting||c.state==CloudState::queued){view.screen=Screen::launching;view.message=c.message;return;}
        view.favoriteCount=static_cast<unsigned>(favorites.size());
        if(catalogMode==CatalogMode::favorites) {
            view.screen=Screen::library;view.title.clear();
            if(catalogPending)return;
            view.catalogFailed=false;view.message.clear();view.page=0;view.hasNext=false;
            const std::uint64_t shown=favoritesRevision*8ull+static_cast<std::uint64_t>(CatalogMode::favorites);
            if(shown==gamesShown)return;
            gamesShown=shown;view.games=favorites;
            for(auto& e:view.games)e.favorite=true;
            return;
        }
        const auto& lib=activeCatalog();
        const bool idleSearch=catalogMode==CatalogMode::search&&searchQuery.empty();
        if(!idleSearch&&catalogError.empty()&&lib.state!=CloudState::catalog){view.screen=Screen::loading;view.message=lib.message;return;}
        view.screen=Screen::library;view.title.clear();
        if(catalogPending)return;
        if(idleSearch||!catalogError.empty()) {
            view.catalogFailed=!idleSearch;view.message=catalogError;
            view.page=0;view.hasNext=false;view.games.clear();gamesShown=noGames;return;
        }
        view.message.clear();view.page=lib.page;view.hasNext=lib.hasNext;
        const std::uint64_t shown=(lib.revision*1024ull+(favoritesRevision&1023ull))*8ull+static_cast<std::uint64_t>(catalogMode);
        if(shown==gamesShown)return;
        gamesShown=shown;view.games.clear();view.games.reserve(lib.count);
        for(unsigned i=0;i<lib.count;++i) {
            const auto& g=lib.games[i];
            auto it=std::find_if(view.games.begin(),view.games.end(),[&](const LibraryItem& existing){return existing.title==g.title;});
            if(it==view.games.end()) {
                LibraryItem entry{g.title,g.store,g.art,g.hero,g.owned,isFavorite(g.title),{{i,g.id,g.store,g.owned,g.supportsPersistence}}};
                view.games.push_back(std::move(entry));
            } else {
                if(it->art.empty()&&*g.art)it->art=g.art;
                if(it->hero.empty()&&*g.hero)it->hero=g.hero;
                if(g.owned)it->owned=true;
                auto same=std::find_if(it->stores.begin(),it->stores.end(),[&](const StoreVariant& s){return s.store==g.store;});
                if(same==it->stores.end())it->stores.push_back({i,g.id,g.store,g.owned,g.supportsPersistence});
                else if(g.owned&&!same->owned)*same={i,g.id,g.store,g.owned,g.supportsPersistence};
            }
        }
        for(auto& entry:view.games) {
            std::stable_sort(entry.stores.begin(),entry.stores.end(),[](const StoreVariant& a,const StoreVariant& b){return a.owned&&!b.owned;});
            if(!entry.stores.empty())entry.store=entry.stores.front().store;
        }
        if(!favorites.empty()) {
            auto snapshotGames=view.games;
            syncFavoritesFrom(snapshotGames);
        }
    }
    void parkForBackground() {
        if(!suspended.active&&*cloud.session().id&&!nativeSeat) {
            opennow_media_note("SESSION pausing WebRTC stream for background (keeping cloud seat alive)");
            suspended={true,false,cloud.session().id,cloud.controlBase(),cloud.view().current,cloud.session().settings};
            stream.stop();
        }
        if(suspended.active) {
            std::lock_guard g(lock);
            view.screen=Screen::launching;view.title=suspended.game.title;
            view.message="Game paused in background...";view.queuePosition=-1;
        }
        {
            std::unique_lock g(lock);
            parked.store(true,std::memory_order_release);
            parkCv.notify_all();
            wakeCv.wait(g,[this]{return !suspending.load(std::memory_order_acquire)||quit.load();});
            parked.store(false,std::memory_order_release);
        }
        if(quit||!suspended.active)return;
        auto seat=std::exchange(suspended,{});
        if(login.view().state!=State::authenticated)return;
        {
            std::lock_guard g(lock);
            view.screen=Screen::launching;view.title=seat.game.title;
            view.message="Reconnecting to your game...";view.queuePosition=-1;
        }
        login.tickAsync(clockUs()/1000000,request(),context(refreshHttp));
        if(seat.native) {
            runNativeSession(seat.game,seat.settings,&seat.id,&seat.control);
        } else {
            const auto r=cloud.resumeRetained(login.cloudToken(),device,clockUs()/1000000,
                seat.id.c_str(),seat.control.c_str(),seat.settings,2,seat.game);
            if(r==RecoveryResult::none) {
                forgetRecord();
                opennow_media_note("SESSION expired while in background; returning to library");
            } else if(r!=RecoveryResult::pending) {
                failure="Could not reconnect to your paused game session";
            }
        }
        publish(clockUs());
    }
    // One failed step must not close the app: end the game, say so, and carry on.
    bool guardedStep() {
        try {return step();}
        catch(const std::exception& e){opennow_media_note((std::string("WORKER failed: ")+e.what()).c_str());}
        stream.stop();
        try {endSession();} catch(const std::exception&) {cleanupPending=true;nextCleanup=0;}
        failure="The app ran into a problem and had to stop what it was doing";
        show(Screen::error,failure.c_str());
        return false;
    }
    void run() {
        opennow_raise_thread_priority(1);
        const auto id=newDeviceId();
        if(id.empty()||!http.ready()||!refreshHttp.ready()){show(Screen::error,"Could not start secure networking");return;}
        std::memcpy(device,id.c_str(),sizeof(device));
        login.restore(device,clockUs()/1000000);
        while(!quit) {
            wake.consume();
            if(suspending.load(std::memory_order_acquire)) {
                parkForBackground();
                continue;
            }
            const bool busy=guardedStep();
            if(quit)break;
            if(suspending.load(std::memory_order_acquire))continue;
            if(stream.active()) {
                if(!busy)stream.wait(2,wake.handle());
            } else {
                std::unique_lock g(lock);
                wakeCv.wait_for(g,std::chrono::milliseconds(10),[this]{return quit.load()||suspending.load(std::memory_order_acquire)||!commands.empty();});
            }
        }
        refreshHttp.cancelled=true;login.finishAsync(clockUs()/1000000);
        stream.stop();
        if(*cloud.session().id)endSession();
    }
};
App::App(VideoSink& v,AudioSink& a,const Device& d):App(v,a,d,{}) {}
App::App(VideoSink& v,AudioSink& a,const Device& d,Services services):worker_(std::make_unique<Worker>(v,a,d,services)) {}
App::~App() {shutdown();}
void App::start() {worker_->thread=std::thread([w=worker_.get()]{w->run();});}
Snapshot App::snapshot() const {std::lock_guard g(worker_->lock);return worker_->view;}
void App::signIn() {worker_->post(Worker::Kind::signIn);}
void App::signOut() {worker_->post(Worker::Kind::signOut);}
// These change the snapshot at once: the worker may be busy for seconds, and the controller must not act on the old state.
void App::launch(unsigned index,const LibraryItem& expected,unsigned storeIndex) {
    auto& w=*worker_;
    {
        std::lock_guard g(w.lock);
        if(w.view.screen!=Screen::library||w.view.catalogLoading)return;
        w.supersede();w.commands.push_back({Worker::Kind::launch,static_cast<int>(index),{},expected,storeIndex});
        w.view.screen=Screen::launching;w.view.title=expected.title;w.view.message="Starting...";w.view.queuePosition=-1;
    }
    w.wake.signal();w.wakeCv.notify_one();
}
void App::toggleFavorite(const LibraryItem& item) {
    if(item.title.empty())return;
    auto& w=*worker_;
    {
        std::lock_guard g(w.lock);
        bool removed=false;
        for(auto it=w.view.games.begin();it!=w.view.games.end();++it) {
            if(it->title!=item.title)continue;
            if(it->favorite) {
                it->favorite=false;removed=true;
                if(w.view.catalogMode==CatalogMode::favorites){w.view.games.erase(it);break;}
            } else {
                it->favorite=true;
            }
        }
        if(removed&&w.view.favoriteCount>0)--w.view.favoriteCount;
        else if(!removed)++w.view.favoriteCount;
        w.commands.push_back({Worker::Kind::favorite,0,{},item});
    }
    w.wake.signal();w.wakeCv.notify_one();
}
void App::page(int d) {
    auto& w=*worker_;
    {std::lock_guard g(w.lock);w.commands.push_back({Worker::Kind::page,d});w.showCatalogLoading();}
    w.wake.signal();w.wakeCv.notify_one();
}
void App::setCatalogMode(CatalogMode mode) {
    auto& w=*worker_;
    {std::lock_guard g(w.lock);w.supersede();w.commands.push_back({Worker::Kind::catalogMode,static_cast<int>(mode)});w.view.catalogMode=mode;w.showCatalogLoading();}
    w.wake.signal();w.wakeCv.notify_one();
}
void App::search(const std::string& query) {
    auto& w=*worker_;
    {
        std::lock_guard g(w.lock);w.supersede();w.commands.push_back({Worker::Kind::search,0,query});
        w.view.catalogMode=CatalogMode::search;w.view.searchQuery=query;w.showCatalogLoading();
    }
    w.wake.signal();w.wakeCv.notify_one();
}
void App::refresh() {
    auto& w=*worker_;
    {std::lock_guard g(w.lock);w.supersede();w.commands.push_back({Worker::Kind::refresh});w.showCatalogLoading();}
    w.wake.signal();w.wakeCv.notify_one();
}
void App::measureRegions() {
    {
        std::lock_guard g(worker_->lock);
        if(worker_->view.measuring)return;
        worker_->view.measuring=true; // from the request, not from when the worker gets to it
        worker_->commands.push_back({Worker::Kind::measure,0});
    }
    worker_->wake.signal();worker_->wakeCv.notify_one();
}
void App::setPreferences(const Preferences& p) {
    {
        std::lock_guard g(worker_->lock);auto& w=*worker_;
        w.view.preferences=w.wanted=p; // shown at once, saved by the worker
        if(w.commands.empty()||w.commands.back().kind!=Worker::Kind::preferences)w.commands.push_back({Worker::Kind::preferences,0});
    }
    worker_->wake.signal();worker_->wakeCv.notify_one();
}
void App::setDevice(const Device& d) {
    {
        std::lock_guard g(worker_->lock);auto& w=*worker_;
        if(w.wantedDevice==d)return;
        w.view.limits.device=w.wantedDevice=d;
        if(w.commands.empty()||w.commands.back().kind!=Worker::Kind::device)w.commands.push_back({Worker::Kind::device,0});
    }
    worker_->wake.signal();worker_->wakeCv.notify_one();
}
void App::back() {
    auto& w=*worker_;
    {
        std::lock_guard g(w.lock);w.commands.push_back({Worker::Kind::back});
        if(w.view.screen==Screen::streaming||w.view.screen==Screen::launching) {
            w.view.message=w.view.screen==Screen::streaming?"Ending your game...":"Cancelling...";w.view.screen=Screen::ending;
        }
    }
    w.wake.signal();w.wakeCv.notify_one();
}
void App::input(const GamepadState& s) noexcept {
    bool wakeNeeded=false;
    {std::lock_guard g(worker_->lock);wakeNeeded=!(worker_->pad==s);worker_->pad=s;}
    if(wakeNeeded)worker_->wake.signal();
}
std::optional<Rumble> App::takeRumble() {std::lock_guard g(worker_->lock);auto r=worker_->rumble;worker_->rumble.reset();return r;}
Media& App::media() noexcept {return worker_->media;}
void App::suspend() {
    if(!worker_||!worker_->thread.joinable())return;
    auto& w=*worker_;
    {
        std::lock_guard g(w.lock);
        if(w.quit)return;
        w.suspending.store(true,std::memory_order_release);
        w.http.cancelled=true;
    }
    w.wake.signal();w.wakeCv.notify_one();
    std::unique_lock g(w.lock);
    w.parkCv.wait_for(g,std::chrono::seconds(3),[&]{return w.parked.load(std::memory_order_acquire)||w.quit.load();});
}
void App::resume() {
    if(!worker_||!worker_->thread.joinable())return;
    auto& w=*worker_;
    {
        std::lock_guard g(w.lock);
        if(w.quit)return;
        w.suspending.store(false,std::memory_order_release);
        w.http.cancelled=false;
    }
    w.wake.signal();w.wakeCv.notify_one();
}
void App::shutdown() noexcept {
    if(!worker_||!worker_->thread.joinable())return;
    {std::lock_guard g(worker_->lock);worker_->quit=true;worker_->suspending.store(false,std::memory_order_release);worker_->http.cancelled=true;}
    worker_->wake.signal();worker_->wakeCv.notify_one();
    worker_->thread.join();
}
}
