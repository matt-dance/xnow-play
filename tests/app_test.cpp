// SPDX-License-Identifier: GPL-3.0-or-later
// Exercise the real app worker, login refresh, cloud parser and store without an NVIDIA account.
#include "app.hpp"
#include "../xbox/navigation.hpp"
#include "platform.h"
#include "secure_store.hpp"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string_view>
#define CHECK(x) do{if(!(x)){std::fprintf(stderr,"%s:%d: %s\n",__FILE__,__LINE__,#x);std::exit(1);}}while(0)
using namespace opennow;
namespace {
struct Sinks:VideoSink,AudioSink {
    bool open(const StreamSettings&) override {return false;}
    DecodeResult decode(const std::uint8_t*,std::size_t) override {return {};}
    void flush() override {}
    void close() override {}
    bool start(audio::Receiver&) override {return false;}
    void stop() override {}
};
enum class Native {refuse,queue,stall,unclear,conflict,ads,keepsSeat};
struct Server {
    std::atomic<Native> native{Native::refuse};std::atomic_uint nativeCreates{0},nativeSeats{0};
    std::atomic_uint64_t seconds{100};
    std::atomic_uint deletes{0},nativeDeletes{0},resumes{0};
    std::atomic_uint launches{0},lastLaunchAppId{0},favoriteAdds{0},favoriteRemoves{0};
    std::atomic_bool secondUser{false},catalogDown{false},favoriteFail{false},hold{false},breakWorker{false};
    std::atomic_bool alphaFavorited{false},deltaFavorited{true};
    static std::uint64_t clock(void* ctx){if(static_cast<Server*>(ctx)->breakWorker.exchange(false))throw std::runtime_error("test");return static_cast<Server*>(ctx)->seconds.load()*1000000ull;}
    static Response request(void* ctx,const char* method,const char* address,const char* body,const char*,const char*) {
        auto& self=*static_cast<Server*>(ctx);
        const std::string_view url(address);
        while(self.hold)std::this_thread::sleep_for(std::chrono::milliseconds(1));
        // Synchronous requests and background refresh own separate buffers.
        thread_local std::string buffer;
        auto json=[](std::string text,long status=200){
            buffer=std::move(text);return Response{status,buffer.data(),buffer.size()};
        };
        if(url.ends_with("/authorize"))return json(R"({"interval":1,"device_code":"fake","user_code":"test","verification_uri":"https://login.nvidia.com/"})");
        if(url.ends_with("/token")) {
            if(std::string_view(body).starts_with("grant_type=refresh_token"))return json(R"({"error":"invalid_grant"})",400);
            return json(R"({"access_token":"fake","refresh_token":"fake","expires_in":120})");
        }
        if(url.ends_with("/userinfo"))return json(self.secondUser?R"({"sub":"B"})":R"({"sub":"A"})");
        if(url.ends_with("/client_token")||url.ends_with("/serverInfo")||url.ends_with("/nettestsession"))return json("{}");
        if(url.ends_with("/serviceUrls"))return json(R"({"gfnServiceInfo":{"gfnServiceEndpoints":[{"idpId":"PDiAhv2kJTFeQ7WOPqiQ2tRZ7lGhR2X11dXvM4TZSxg","streamingServiceUrl":"https://test.geforcenow.com/"}]}})");
        if(url.ends_with("/graphql")) {
            const std::string_view payload(body?body:"");
            if(payload.find("AddFavoriteApp")!=payload.npos) {
                if(self.favoriteFail)return {503};
                ++self.favoriteAdds;
                if(payload.find("app-alpha")!=payload.npos){self.alphaFavorited=true;return json(R"({"data":{"addFavoriteApp":{"app":{"id":"app-alpha"}}}})");}
                if(payload.find("app-delta")!=payload.npos){self.deltaFavorited=true;return json(R"({"data":{"addFavoriteApp":{"app":{"id":"app-delta"}}}})");}
                return json(R"({"errors":[{"message":"unknown app"}]})");
            }
            if(payload.find("RemoveFavoriteApp")!=payload.npos) {
                if(self.favoriteFail)return {503};
                ++self.favoriteRemoves;
                if(payload.find("app-alpha")!=payload.npos){self.alphaFavorited=false;return json(R"({"data":{"removeFavoriteApp":{"app":{"id":"app-alpha"}}}})");}
                if(payload.find("app-delta")!=payload.npos){self.deltaFavorited=false;return json(R"({"data":{"removeFavoriteApp":{"app":{"id":"app-delta"}}}})");}
                return json(R"({"errors":[{"message":"unknown app"}]})");
            }
            if(self.catalogDown)return {503};
            if(payload.find("GetGameSection")!=payload.npos) {
                std::string items;
                if(!self.secondUser) {
                    if(self.alphaFavorited)items+=R"({"__typename":"GameItem","app":{"id":"app-alpha","title":"Alpha","images":{"GAME_BOX_ART":"https://img.nvidiagrid.net/apps/test.jpg","HERO_IMAGE":"https://img.nvidiagrid.net/apps/hero.jpg"},"variants":[{"id":"1","appStore":"Steam","gfn":{"library":{"status":"PLATFORM_SYNC","selected":true}}},{"id":"2","appStore":"Xbox","gfn":{"library":{"status":"MANUAL","selected":false}}}]}})";
                    if(self.deltaFavorited) {
                        if(!items.empty())items+=',';
                        items+=R"({"__typename":"GameItem","app":{"id":"app-delta","title":"Delta","images":{"GAME_BOX_ART":"https://img.nvidiagrid.net/apps/delta.jpg"},"variants":[{"id":"9","appStore":"Steam","gfn":{"library":{"status":"NOT_OWNED","selected":false}}}]}})";
                    }
                }
                return json(R"({"data":{"panels":[{"id":"fav","name":"FAVORITES","sections":[{"id":"s1","title":"Favorites","items":[)"+items+R"(]}]}]}})");
            }
            const bool fav=!self.secondUser&&self.alphaFavorited;
            return json(std::string(R"({"data":{"apps":{"items":[{"id":")")+(self.secondUser?"app-beta":"app-alpha")+
                R"(","title":")"+(self.secondUser?"Beta":"Alpha")+R"(","library":{"favorited":)"+(fav?"true":"false")+
                R"(},"images":{"GAME_BOX_ART":"https://img.nvidiagrid.net/apps/test.jpg","HERO_IMAGE":"https://img.nvidiagrid.net/apps/hero.jpg"},"variants":[{"id":"3","appStore":"Epic Games Store","gfn":{"library":{"status":"NOT_OWNED","selected":false}}},{"id":"2","appStore":"Xbox","gfn":{"library":{"status":"MANUAL","selected":false}}},{"id":"1","appStore":"Steam","gfn":{"library":{"status":"PLATFORM_SYNC","selected":true}}}]}],"pageInfo":{"hasNextPage":false}}}})");
        }
        if(url.find("/subscriptions?")!=url.npos)return json(self.secondUser?R"({"membershipTier":"FREE"})":R"({"membershipTier":"ULTIMATE"})");
        if(std::string_view(method)=="PUT"&&url.find("/v2/session/")!=url.npos) {
            ++self.resumes;
            return json(R"({"requestStatus":{"statusCode":1},"session":{"status":3,"sessionId":"seat6","signalingUrl":"wss://test.geforcenow.com/nvst/"}})");
        }
        if(std::string_view(method)=="DELETE") {
            if(url.ends_with("/native")){if(self.native==Native::keepsSeat)return {503};++self.nativeDeletes;return {204};}
            CHECK(url.ends_with("/leftover")||url.ends_with("/seat4")); // never delete an expired queue or another user's session
            return {++self.deletes==1?503L:204L};
        }
        if(url.find("/v2/session?")!=url.npos) {
            const std::string_view payload(body);
            if(payload.find(R"("streamerVersion":"14")")!=payload.npos) {
                const Native mode=self.native;const bool uhd=mode==Native::queue;++self.nativeCreates;
                CHECK(payload.find(uhd?R"("widthInPixels":3840)":R"("widthInPixels":1920)")!=payload.npos&&payload.find(uhd?R"("framesPerSecond":120)":R"("framesPerSecond":60)")!=payload.npos);
                if(mode==Native::refuse)return json(R"({"requestStatus":{"statusCode":4}})",400);
                if(mode==Native::unclear)return {503};
                if(mode==Native::conflict)return json(R"({"requestStatus":{"statusCode":11}})",403);
                ++self.nativeSeats;
                return json(R"({"requestStatus":{"statusCode":1},"session":{"status":1,"sessionId":"native"}})");
            }
            CHECK(self.nativeDeletes==self.nativeSeats); // the native seat is gone before another one is asked for
            if(const auto pos=payload.find(R"("appId":)");pos!=payload.npos)
                self.lastLaunchAppId=static_cast<unsigned>(std::atoi(payload.data()+pos+8));
            ++self.launches;
            if(self.launches==3)return {0,nullptr,0,"Could not connect to 192.0.2.1"};
            return json(std::string(R"({"requestStatus":{"statusCode":1},"session":{"status":"queued","queuePosition":4,"sessionId":"seat)")+
                        std::to_string(self.launches)+R"("}})");
        }
        if(url.ends_with("/native"))return json(self.native==Native::queue?R"({"session":{"status":1,"queuePosition":7,"sessionId":"native"}})":
            self.native==Native::ads?R"({"session":{"status":1,"queuePosition":7,"sessionAdsRequired":true,"sessionId":"native"}})":R"({"session":{"status":1,"sessionId":"native"}})");
        if(url.ends_with("/seat1"))return {404};
        if(url.ends_with("/seat2"))return json(R"({"requestStatus":{"statusCode":1},"session":{"status":"finished","sessionId":"seat2"}})");
        if(url.ends_with("/seat4")||url.ends_with("/seat5"))return {503};
        if(url.ends_with("/seat6"))return json(R"({"requestStatus":{"statusCode":1},"session":{"status":2,"sessionId":"seat6","sessionRequestData":{"appId":1,"clientPlatformName":"browser","metaData":[{"key":"GSStreamerType","value":"WebRTC"}]}}})");
        std::fprintf(stderr,"Unexpected test URL %s\n",address);std::abort();
    }
};
template<class F> Snapshot waitFor(App& app,F ready) {
    for(int i=0;i<600;++i) {
        auto v=app.snapshot();
        if(ready(v))return v;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    std::fprintf(stderr,"Timed out: %s\n",app.snapshot().message.c_str());std::exit(1);
}
// The controller, one press at a time.
struct Pad {
    App& app;Navigation nav;std::uint64_t now=1000000;
    bool hold(const Snapshot& v,std::uint16_t buttons,std::uint64_t us=16000){GamepadState s;s.connected=true;s.buttons=buttons;now+=us;return nav.update(v,s,now,app);}
    bool press(const Snapshot& v,std::uint16_t buttons){hold(v,buttons);return hold(v,0);}
    bool press(std::uint16_t buttons){hold(app.snapshot(),buttons);return hold(app.snapshot(),0);}
};
void quickMenu(App& app) {
    Pad pad{app};const auto& ui=pad.nav.ui();
    Snapshot game;game.screen=Screen::streaming;game.signedIn=true;
    CHECK(pad.hold(game,0)&&pad.hold(game,padMenu)&&!ui.quickMenu);
    CHECK(!pad.press(game,padView|padMenu)&&ui.quickMenu);
    CHECK(pad.press(game,padB)&&!ui.quickMenu);
    pad.press(game,padView|padMenu);pad.press(game,padUp);
    CHECK(ui.quickRow==static_cast<unsigned>(QuickRow::endGame));
    pad.press(game,padA);CHECK(ui.dialog==Dialog::endGame&&ui.dialogFocus==0);
    CHECK(!pad.press(game,padA)&&ui.dialog==Dialog::none&&ui.quickMenu); // keeps playing unless chosen
    CHECK(pad.press(game,padView|padMenu)&&!ui.quickMenu);
    pad.hold(game,padView|padMenu);pad.hold(game,padView|padMenu,700000);CHECK(ui.exitHold>.4f&&ui.exitHold<.5f);
    CHECK(!pad.hold(game,padView|padMenu,900000)&&!ui.quickMenu);
    CHECK(!pad.hold(game,padView|padMenu,900000)); // ends it once
    // Pressing B while a game ends never signs out, even if the login needs attention just then.
    game.screen=Screen::ending;game.signedIn=false;game.canSignOut=true;pad.hold(game,0);pad.press(game,padB);
    std::this_thread::sleep_for(std::chrono::milliseconds(30));CHECK(app.snapshot().signedIn);
}
// What NVIDIA says about a session after its stream ended decides between "back to your games" and an error.
void sessionChecks() {
    struct Fake {
        Server server;Response next;std::string body;
        static Response request(void* ctx,const char* method,const char* url,const char* sent,const char* token,const char* device) {
            auto& self=*static_cast<Fake*>(ctx);
            if(!std::string_view(url).ends_with("/v2/session/seat1"))return Server::request(&self.server,method,url,sent,token,device);
            CHECK(std::string_view(method)=="GET");return self.next;
        }
    } fake;
    Cloud cloud(Fake::request,&fake);
    CHECK(cloud.checkSession("jwt","device")==SessionCheck::over); // nothing was started
    cloud.load("jwt","device","",false);cloud.launchEntry(CatalogSource::browse,0,"jwt","device",1,{},2);
    CHECK(std::string_view(cloud.session().id)=="seat1");
    const auto answer=[&](const char* status,const char* id="seat1"){
        fake.body=std::string(R"({"requestStatus":{"statusCode":1},"session":{"status":)")+status+R"(,"sessionId":")"+id+R"("}})";
        fake.next={200,fake.body.data(),fake.body.size()};return cloud.checkSession("jwt","device");
    };
    CHECK(answer("7")==SessionCheck::over&&answer("\"finished\"")==SessionCheck::over);
    CHECK(answer("3")==SessionCheck::running&&answer("6")==SessionCheck::running);
    CHECK(answer("\"new state\"")==SessionCheck::unknown&&answer("7","other")==SessionCheck::unknown);
    for(long status:{404L,410L}){fake.next={status};CHECK(cloud.checkSession("jwt","device")==SessionCheck::over);}
    for(long status:{401L,503L}){fake.next={status};CHECK(cloud.checkSession("jwt","device")==SessionCheck::unknown);}
    fake.next={0,nullptr,0,"no network"};CHECK(cloud.checkSession("jwt","device")==SessionCheck::unknown);
    CHECK(std::string_view(cloud.session().id)=="seat1"); // asking changes nothing
}
Snapshot screen(App& app,Screen target){return waitFor(app,[=](const Snapshot& v){return v.screen==target;});}
}
int main() {
    sessionChecks();
    const auto root=std::filesystem::temp_directory_path()/("opennow-app-"+std::to_string(opennow_clock_us()));
    CHECK(std::filesystem::create_directory(root));
    opennow_set_paths(root.string().c_str(),"core/assets");opennow_open_log("app.log",1);
    const char* path=opennow_storage_file("session.bin");
    struct {char magic[8]="ONSESS1",id[128]="leftover",control[512]="https://test.geforcenow.com/";} old;
    CHECK(secureStore::write(path,&old,sizeof(old)));
    Server server;Sinks sinks;App app(sinks,sinks,Device{},{Server::request,&server,Server::clock});
    app.start();
    auto login=[&]{
        screen(app,Screen::signIn);app.signIn();
        waitFor(app,[](const Snapshot& v){return !v.code.empty();});++server.seconds;
    };
    login();
    waitFor(app,[](const Snapshot& v){return v.message=="Ending the previous game...";});
    CHECK(server.deletes==1&&std::filesystem::exists(path));
    server.seconds+=10;
    auto first=screen(app,Screen::library);
    CHECK(server.deletes==2&&!std::filesystem::exists(path));
    CHECK(first.games.size()==1&&first.games[0].title=="Alpha"&&first.games[0].appId=="app-alpha"&&!first.games[0].favorite&&std::string_view(first.limits.plan.tier)=="ULTIMATE");
    // Preferred (selected) owned variant sorts before non-selected owned variants.
    CHECK(first.games[0].stores.size()==2&&first.games[0].stores[0].store=="Steam"&&first.games[0].stores[0].selected&&first.games[0].stores[1].store=="Xbox");
    CHECK(first.games[0].art=="https://img.nvidiagrid.net/apps/test.jpg");
    CHECK(first.games[0].hero=="https://img.nvidiagrid.net/apps/hero.jpg"&&first.games[0].owned);
    // Console Mode catalog switching: All Games browse -> Search -> back to My Games.
    app.setCatalogMode(CatalogMode::browse);
    auto browsed=waitFor(app,[](const Snapshot& v){return v.catalogMode==CatalogMode::browse&&!v.catalogLoading&&!v.games.empty();});
    // Multi-store games combine into one entry with selected/owned stores sorted first.
    CHECK(browsed.games.size()==1&&browsed.games[0].title=="Alpha"&&browsed.games[0].stores.size()==3);
    CHECK(browsed.games[0].stores[0].store=="Steam"&&browsed.games[0].stores[0].owned&&browsed.games[0].stores[0].selected);
    CHECK(browsed.games[0].stores[1].store=="Xbox"&&browsed.games[0].stores[1].owned);
    CHECK(browsed.games[0].stores[2].store=="Epic Games Store"&&!browsed.games[0].stores[2].owned);
    app.search("Alpha");
    auto searched=waitFor(app,[](const Snapshot& v){return v.catalogMode==CatalogMode::search&&v.searchQuery=="Alpha"&&!v.catalogLoading&&!v.games.empty();});
    CHECK(searched.games[0].title=="Alpha");
    // All Games stays cached independently of Search, so switching back is instant even while the network is held.
    server.hold=true;app.setCatalogMode(CatalogMode::browse);
    waitFor(app,[](const Snapshot& v){return v.catalogMode==CatalogMode::browse&&!v.catalogLoading&&!v.games.empty();});
    // While a refresh request is in flight the old games are gone, so a press cannot start one of them.
    app.refresh();
    for(int i=0;i<20;++i) {
        const auto v=app.snapshot();CHECK(v.catalogMode==CatalogMode::browse&&v.catalogLoading&&v.games.empty()&&v.screen==Screen::library);
        app.launch(0,first.games[0]);std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    server.hold=false;
    waitFor(app,[](const Snapshot& v){return v.catalogMode==CatalogMode::browse&&!v.catalogLoading&&!v.games.empty();});
    CHECK(server.launches==0);
    // A catalog failure stays inside its tab.
    server.catalogDown=true;app.refresh();
    auto failed=waitFor(app,[](const Snapshot& v){return v.catalogFailed;});
    CHECK(failed.screen==Screen::library&&!failed.message.empty()&&failed.games.empty()&&!failed.catalogLoading);
    app.setCatalogMode(CatalogMode::library);
    waitFor(app,[](const Snapshot& v){return v.catalogMode==CatalogMode::library&&!v.catalogFailed&&!v.games.empty();});
    app.setCatalogMode(CatalogMode::browse);waitFor(app,[](const Snapshot& v){return v.catalogFailed;});
    server.catalogDown=false;app.refresh();
    waitFor(app,[](const Snapshot& v){return !v.catalogFailed&&!v.catalogLoading&&!v.games.empty();});
    app.setCatalogMode(CatalogMode::library);
    waitFor(app,[](const Snapshot& v){return v.catalogMode==CatalogMode::library&&!v.catalogLoading&&!v.games.empty();});
    // Rapidly alternate the grid, search, details and settings while the catalog is busy.
    // The render loop consumes the same pre-input snapshot for the rest of each frame.
    {
        Pad pad{app};
        server.hold=true;
        for(unsigned i=0;i<125;++i) {
            pad.press(padRB);pad.press(padDown);pad.press(padA);
            pad.press(padB);pad.press(padY);pad.press(padB);
            pad.press(padMenu);pad.press(padDown);pad.press(padB);
            CHECK(pad.nav.ui().tab==ConsoleTab::myLibrary);
        }
        server.hold=false;
        waitFor(app,[](const Snapshot& v){return v.catalogMode==CatalogMode::library&&!v.catalogLoading&&v.games.size()==1;});
        CHECK(server.launches==0);
    }
    // An unexpected failure ends in a message, not in a closed app.
    server.breakWorker=true;screen(app,Screen::error);app.back();screen(app,Screen::library);
    // Only the game that was on screen can start.
    app.launch(0,{"Another game","Steam","","",true});
    screen(app,Screen::library);CHECK(server.launches==0);
    // Server-side NVIDIA Favorites + 5-tab navigation + native Xbox keyboard search + UI sound cues.
    {
        Pad pad{app};const auto& ui=pad.nav.ui();
        const auto settled=[&]{waitFor(app,[](const Snapshot& v){return !v.catalogLoading;});pad.press(0);};
        // First visit to My Favorites fetches NVIDIA's server-side FAVORITES panel (Delta), not local favorites.json.
        pad.press(padLB);CHECK(ui.tab==ConsoleTab::favorites&&pad.nav.takeSound()==UiSound::tabSwitch);
        auto favView=waitFor(app,[](const Snapshot& v){return v.catalogMode==CatalogMode::favorites&&!v.catalogLoading&&v.games.size()==1;});
        CHECK(favView.games[0].title=="Delta"&&favView.games[0].appId=="app-delta"&&favView.games[0].favorite&&favView.favoriteCount==1);
        CHECK(!std::filesystem::exists(opennow_storage_file("favorites.json")));
        // Switching back to My Library and then back to My Favorites uses independent caches (instant even while network is held).
        server.hold=true;
        pad.press(padRB);CHECK(ui.tab==ConsoleTab::myLibrary);
        waitFor(app,[](const Snapshot& v){return v.catalogMode==CatalogMode::library&&!v.catalogLoading&&v.games.size()==1;});
        pad.press(padLB);CHECK(ui.tab==ConsoleTab::favorites);
        waitFor(app,[](const Snapshot& v){return v.catalogMode==CatalogMode::favorites&&!v.catalogLoading&&v.games.size()==1;});
        pad.press(padRB);CHECK(ui.tab==ConsoleTab::myLibrary);
        waitFor(app,[](const Snapshot& v){return v.catalogMode==CatalogMode::library&&!v.catalogLoading&&v.games.size()==1;});
        server.hold=false;
        // Failed AddFavoriteApp cleanly reverts the optimistic star without crashing or mutating NVIDIA state.
        server.favoriteFail=true;
        pad.press(padX);CHECK(pad.nav.takeSound()==UiSound::toggle);
        waitFor(app,[](const Snapshot& v){return v.games.size()==1&&!v.games[0].favorite;});
        CHECK(server.favoriteAdds==0);
        server.favoriteFail=false;
        // Press X in My Library to favorite Alpha on NVIDIA (AddFavoriteApp), then switch to My Favorites (instant cache sync!).
        pad.press(padX);CHECK(pad.nav.takeSound()==UiSound::toggle);
        waitFor(app,[&](const Snapshot& v){return server.favoriteAdds==1&&v.games.size()==1&&v.games[0].favorite;});
        server.hold=true;
        pad.press(padLB);CHECK(ui.tab==ConsoleTab::favorites);
        auto twoFavs=waitFor(app,[](const Snapshot& v){return v.catalogMode==CatalogMode::favorites&&!v.catalogLoading&&v.games.size()==2;});
        CHECK(twoFavs.games[0].title=="Alpha"&&twoFavs.games[1].title=="Delta"&&twoFavs.favoriteCount==2);
        server.hold=false;
        // Unfavoriting from inside the Details dialog on My Favorites sends RemoveFavoriteApp and closes Details cleanly.
        pad.press(0);pad.press(padA);CHECK(ui.dialog==Dialog::details&&ui.dialogFocus==0);
        pad.press(padY);CHECK(ui.dialog==Dialog::none&&pad.nav.takeSound()==UiSound::toggle);
        waitFor(app,[&](const Snapshot& v){return server.favoriteRemoves==1&&v.games.size()==1&&v.games[0].title=="Delta"&&v.favoriteCount==1;});
        pad.press(padRB);CHECK(ui.tab==ConsoleTab::myLibrary);settled();
        CHECK(app.snapshot().games.size()==1&&!app.snapshot().games[0].favorite);
        pad.press(padRB);CHECK(ui.tab==ConsoleTab::allGames);settled();
        pad.press(padMenu);CHECK(ui.tab==ConsoleTab::settings);pad.press(padB);CHECK(ui.tab==ConsoleTab::allGames);settled();
        // Pressing Y opens Search and requests the native Xbox keyboard popup.
        pad.press(padY);CHECK(ui.tab==ConsoleTab::search&&pad.nav.takeKeyboardRequest());
        pad.nav.setKeyboardOpen(true);
        pad.nav.onKeyboardText("Alpha");CHECK(ui.searchInput=="Alpha");
        pad.nav.onKeyboardSubmit("Alpha",app);settled();
        CHECK(ui.searchOnResults&&app.snapshot().searchQuery=="Alpha");
        // Pressing A on a game opens the game screen where the player can choose which store to launch or toggle favorite.
        pad.press(padA);CHECK(ui.dialog==Dialog::details&&ui.dialogFocus==0);
        pad.press(padRight);CHECK(ui.dialog==Dialog::details&&ui.dialogFocus==1);
        pad.press(padRight);CHECK(ui.dialog==Dialog::details&&ui.dialogFocus==2);
        pad.press(padLeft);CHECK(ui.dialog==Dialog::details&&ui.dialogFocus==1);
        pad.press(padB);CHECK(ui.dialog==Dialog::none);
        pad.press(padView);CHECK(ui.dialog==Dialog::account&&ui.dialogFocus==0);pad.press(padA);
        CHECK(ui.dialog==Dialog::none&&app.snapshot().signedIn);
        pad.press(padB);pad.press(padB);CHECK(ui.tab==ConsoleTab::myLibrary);settled();
        quickMenu(app);screen(app,Screen::library);CHECK(server.launches==0);
    }
    // Cancel a queued native stream. Record ownership before polling, then release only that seat.
    {
        const auto saved=app.snapshot().preferences;
        auto uhd=saved;uhd.height=2160;uhd.fps=120;uhd.mbps=100;uhd.codec=CodecChoice::automatic;
        server.native=Native::queue;app.setPreferences(uhd);app.launch(0,app.snapshot().games.at(0));
        waitFor(app,[&](const Snapshot& v){return v.screen==Screen::launching&&v.queuePosition==7&&std::filesystem::exists(path);});
        std::vector<unsigned char> bytes;
        CHECK(secureStore::read(path,bytes,4096)&&bytes.size()>sizeof(old));
        CHECK(std::string_view(reinterpret_cast<const char*>(bytes.data()),7)=="ONSESS3");
        app.back();screen(app,Screen::library);
        CHECK(server.nativeDeletes==1&&server.launches==0&&!std::filesystem::exists(path));
        app.setPreferences(saved);
    }
    // WebRTC takes over only when that cannot start a second session or repeat the same refusal.
    for(auto mode:{Native::unclear,Native::conflict,Native::ads,Native::keepsSeat}) {
        const unsigned creates=server.nativeCreates;
        server.native=mode;app.launch(0,app.snapshot().games.at(0));screen(app,Screen::error);
        CHECK(server.nativeCreates==creates+1&&server.launches==0&&std::filesystem::exists(path)==(mode==Native::keepsSeat));
        server.native=Native::refuse;app.back(); // also retries ending a seat
        screen(app,Screen::library);CHECK(server.nativeDeletes==server.nativeSeats);
    }
    auto queue=[&](const char* id){
        app.launch(0,app.snapshot().games.at(0));CHECK(app.snapshot().screen==Screen::launching&&app.snapshot().title=="Alpha");
        waitFor(app,[](const Snapshot& v){CHECK(v.screen==Screen::launching);return v.queuePosition==4;}); // no other screen in between
        std::vector<unsigned char> bytes;
        CHECK(secureStore::read(path,bytes,4096)&&bytes.size()>sizeof(old));
        CHECK(std::string_view(reinterpret_cast<const char*>(bytes.data()+8),128).starts_with(id));
    };
    for(auto id:{"seat1","seat2"}) {
        server.native=id[4]=='1'?Native::refuse:Native::stall;
        if(id[4]=='2'){auto p=app.snapshot().preferences;p.codec=CodecChoice::hevc;app.setPreferences(p);} // another mode gets its own try
        queue(id);server.seconds+=3;screen(app,Screen::error);
        CHECK(!std::filesystem::exists(path));
        app.back();screen(app,Screen::library);
    }
    CHECK(server.nativeSeats==4&&server.nativeDeletes==4);
    // A mode that fell back starts over WebRTC directly from then on.
    server.nativeCreates=0;
    app.launch(0,app.snapshot().games.at(0));screen(app,Screen::error);CHECK(server.nativeCreates==0&&server.launches==3);
    app.back();screen(app,Screen::library);
    // Choosing WebRTC skips the native attempt, and picking a specific store launches that store's appId.
    {
        auto p=app.snapshot().preferences;p.codec=CodecChoice::automatic;p.fps=30;p.engine=EngineChoice::webrtc;app.setPreferences(p);
    }
    app.launch(0,app.snapshot().games.at(0),1); // second store variant: Xbox (id=2)
    waitFor(app,[](const Snapshot& v){CHECK(v.screen==Screen::launching);return v.queuePosition==4;});
    CHECK(server.nativeCreates==0&&server.lastLaunchAppId==2);
    server.hold=true;app.back();CHECK(app.snapshot().screen==Screen::ending);
    std::this_thread::sleep_for(std::chrono::milliseconds(30));CHECK(app.snapshot().screen==Screen::ending);
    server.hold=false;screen(app,Screen::library);CHECK(server.deletes==3&&!std::filesystem::exists(path));
    queue("seat5");
    // Background suspend preserves the cloud session (zero DELETE!) and resume reconnects via PUT RESUME.
    {
        const unsigned deletesBefore=server.deletes.load();
        app.suspend();
        CHECK(server.deletes.load()==deletesBefore);
        CHECK(app.snapshot().screen==Screen::launching);
        app.resume();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    server.seconds+=61; // refresh rejected while the first user has a queued session
    auto signedOut=screen(app,Screen::signIn);
    CHECK(signedOut.games.empty()&&signedOut.title.empty()&&!signedOut.limits.plan.loaded);
    server.secondUser=true;login();
    auto second=screen(app,Screen::library);
    CHECK(second.games.size()==1&&second.games[0].title=="Beta"&&std::string_view(second.limits.plan.tier)=="FREE");
    CHECK(server.deletes==3&&std::filesystem::exists(path));
    // Network KBM toggle in App starts encrypted LAN receiver, pairs with sender, rotates PIN, and never logs PIN or IPs.
    std::string usedPin;
    {
        Device d{};d.console=Console::seriesX;Sinks kbmSinks;
        App kbmApp(kbmSinks,kbmSinks,d,{Server::request,&server,Server::clock,0});
        kbmApp.start();
        auto p=kbmApp.snapshot().preferences;p.remoteInput=true;
        kbmApp.setPreferences(p);
        auto st=waitFor(kbmApp,[](const Snapshot& v){return v.remoteInput.enabled&&v.remoteInput.port!=0&&v.remoteInput.pin.size()==4;});
        usedPin=st.remoteInput.pin;
        lan::Sender sender;std::string err;
        CHECK(sender.connect("127.0.0.1",st.remoteInput.port,usedPin,"TestPC",800,&err));
        waitFor(kbmApp,[](const Snapshot& v){return v.remoteInput.connected&&v.remoteInput.peerName=="TestPC";});
        kbmApp.rotateRemoteInputPin();
        waitFor(kbmApp,[](const Snapshot& v){return v.remoteInput.enabled&&!v.remoteInput.connected;});
        p.remoteInput=false;kbmApp.setPreferences(p);
        waitFor(kbmApp,[](const Snapshot& v){return !v.remoteInput.enabled;});
        kbmApp.shutdown();
    }
    app.shutdown();
    opennow_close_log();
    std::ifstream file(root/"app.log");
    std::string log((std::istreambuf_iterator<char>(file)),{});
    CHECK(log.find("LAUNCH failed")!=log.npos&&log.find("192.0.2.1")==log.npos&&log.find("seat5")==log.npos);
    CHECK(log.find("127.0.0.1")==log.npos&&log.find("KBM receiver enabled")!=log.npos&&log.find("KBM sender connected")!=log.npos);
    file.close();
    for(int i=0;i<3;++i){opennow_open_log("app.log",0);opennow_media_note("APP start");opennow_close_log();}
    std::ifstream original(root/"app.log.prev3");
    CHECK(original.good()&&std::string((std::istreambuf_iterator<char>(original)),{})==log);
    original.close();
    std::filesystem::remove_all(root);
}
