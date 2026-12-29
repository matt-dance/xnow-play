// SPDX-License-Identifier: GPL-3.0-or-later
// Checks for the code this port adds or changes. Upstream's own tests cover the rest.
#include "app.hpp"
#include "classic_dtls.hpp"
#include "classic_input.hpp"
#include "input/kbm_relay.hpp"
#include "../xbox/library_grid.hpp"
#include "../xbox/display_modes.hpp"
#include "../xbox/pad_gate.hpp"
#include "platform.h"
#include "vendor/cJSON.h"
#include "secure_store.hpp"
#include "stream/audio_playout.hpp"
#include "stream/input_wire.hpp"
extern "C" {
#include "peer.h"
#include "socket.h"
}
#ifndef _WIN32
#include <unistd.h>
#endif
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <thread>
#define CHECK(x) do{if(!(x)){std::fprintf(stderr,"%s:%d: %s\n",__FILE__,__LINE__,#x);std::exit(1);}}while(0)
using namespace opennow;
namespace {
struct FakeVideo:VideoSink {
    std::atomic_int decoded{0},flushed{0};std::atomic_bool fail{false};bool closed=false;
    bool open(const StreamSettings&) override {return true;}
    DecodeResult decode(const std::uint8_t*,std::size_t) override {if(fail)return {false,0,0,0,-7};++decoded;return {true,1,1920,1080,0};}
    void flush() override {++flushed;}
    void close() override {closed=true;}
};
struct FakeAudio:AudioSink {bool start(audio::Receiver&) override {return true;}void stop() override {}};
template<class F> bool eventually(F f){for(int i=0;i<200;++i){if(f())return true;std::this_thread::sleep_for(std::chrono::milliseconds(5));}return false;}
// Cover workers, catalog requests and login refresh invoke mbedTLS/PSA concurrently.
void concurrentTls() {
    std::atomic_bool go=false;
    std::vector<std::thread> workers;
    for(int t=0;t<4;++t)workers.emplace_back([&]{
        while(!go.load(std::memory_order_acquire))std::this_thread::yield();
        for(int i=0;i<6;++i) {
            classic::dtls::Endpoint ep;std::string fp,err;
            CHECK(ep.init(true,fp,err)&&!fp.empty());
        }
    });
    go.store(true,std::memory_order_release);
    for(auto& w:workers)w.join();
}
// The account refresh worker can parse a reply while the catalog worker is loading a page.
void concurrentReplies() {
    constexpr char catalog[]=R"({"data":{"apps":{"items":[],"pageInfo":{"hasNextPage":false}}}})";
    constexpr char refresh[]=R"({"expires_in":3600})";
    std::atomic_bool go=false;
    auto parse=[&](const char* reply,const char* key){
        while(!go.load())std::this_thread::yield();
        for(unsigned i=0;i<1000;++i){
            auto* value=cJSON_ParseWithLengthOpts(reply,std::strlen(reply)+1,nullptr,true);
            CHECK(cJSON_GetObjectItemCaseSensitive(value,key));
            cJSON_Delete(value);
        }
    };
    std::thread login(parse,refresh,"expires_in");
    go=true;parse(catalog,"data");login.join();
}
// A failing sign-in is retried less and less often while NVIDIA answers, and quickly when nothing answers.
void signInRetries() {
    struct Fake {
        Response failure{};unsigned requests=0;std::string reply;
        static Response request(void* ctx,const char*,const char* url,const char*,const char*,const char*) {
            auto& f=*static_cast<Fake*>(ctx);++f.requests;
            auto json=[&](const char* text){f.reply=text;return Response{200,f.reply.data(),f.reply.size()};};
            if(f.failure.status||f.failure.error)return f.failure;
            const std::string_view u(url);
            if(u.ends_with("/authorize"))return json(R"({"interval":1,"device_code":"fake","user_code":"test","verification_uri":"https://login.nvidia.com/"})");
            if(u.ends_with("/token"))return json(R"({"access_token":"fake","refresh_token":"fake","expires_in":120})");
            if(u.ends_with("/userinfo"))return json(R"({"sub":"A"})");
            return json("{}");
        }
    } fake;
    Login login(Fake::request,&fake);
    std::uint64_t now=100;
    login.begin("00000000-0000-0000-0000-000000000000",now);login.tick(now+=2);
    CHECK(login.view().state==State::authenticated);
    const auto nextTry=[&]{const auto start=now,before=static_cast<std::uint64_t>(fake.requests);while(fake.requests==before)login.tick(++now);return now-start;};
    fake.failure={429};nextTry();
    for(unsigned wait:{30u,60u,120u,240u,300u,300u})CHECK(nextTry()==wait);
    fake.failure={};nextTry();CHECK(login.view().state==State::authenticated);
    fake.failure={0,nullptr,0,"no network"};nextTry();
    for(int i=0;i<3;++i)CHECK(nextTry()==30);
    fake.failure={429};CHECK(nextTry()==30&&nextTry()==30&&nextTry()==60); // success started the waits over
}
void libraryNavigation() {
    CHECK(artworkUrl("https://img.nvidiagrid.net/apps/example/cover.jpg"));
    CHECK(artworkUrl("https://img.nvidiagrid.net/apps/example/cover.jpg;f=jpg;w=480"));
    CHECK(artworkUrl("https://img.nvidiagrid.net/apps/example/hero.jpg;f=jpg;w=960"));
    CHECK(!artworkUrl("https://img.nvidiagrid.net/apps/example/cover.jpg?token=1"));
    CHECK(!artworkUrl("https://example.com/apps/cover.jpg"));
    CHECK(!artworkUrl("https://img.nvidiagrid.net/apps/../private"));
    // Rows of seven. The wide first game takes two columns, so its row holds six.
    CHECK(consoleGrid::cellOf(0,true).colSpan==2&&consoleGrid::cellOf(1,true).col==2&&consoleGrid::cellOf(6,true).row==1&&consoleGrid::cellOf(6,true).col==0);
    CHECK(consoleGrid::move(0,16,1,0,true)==1&&consoleGrid::move(0,16,0,1,true)==6&&consoleGrid::move(5,16,1,0,true)==5);
    CHECK(consoleGrid::move(6,16,0,-1,true)==0&&consoleGrid::move(7,16,0,-1,true)==0&&consoleGrid::move(8,16,0,-1,true)==1);
    CHECK(consoleGrid::firstRow(0,true)==0&&consoleGrid::firstRow(12,true)==0&&consoleGrid::firstRow(13,true)==1);
    CHECK(consoleGrid::move(12,16,0,1,true)==15); // a short last row takes its last game
    CHECK(consoleGrid::move(0,14,0,1,false)==7&&consoleGrid::move(7,14,0,-1,false)==0);
    CHECK(!std::strcmp(consoleKeyboard::label(1,0),"Q")&&!std::strcmp(consoleKeyboard::label(3,9),"Search"));
}
void gamepad() {
    CHECK(stick(0.04,0,5)==std::pair(std::int16_t(0),std::int16_t(0)));
    CHECK(stick(1,0,5).first==32767&&stick(0,-1,5).second==-32767&&stick(0,1,5).second==32767);
    CHECK(trigger(0)==0&&trigger(1)==255&&trigger(2)==255);
    GamepadState s;s.connected=true;s.buttons=padA;s.triggers=trigger(1)<<8;
    const auto wire=wire::gamepad(s,2,0);
    CHECK(wire.size()==38&&wire[0]==12&&wire[13]==0x10&&wire[15]==0xff);
}
void padGate() {
    PadGate gate;GamepadState pad;pad.connected=true;pad.lx=20000;pad.ly=-20000;pad.ry=30000;pad.triggers=0x8040;
    // The button that closed the menu stays hidden until released. The sticks are the game's at once, on both axes.
    gate.open(padA);pad.buttons=padA|padX;
    auto seen=gate.filter(pad);CHECK(seen.buttons==padX&&seen.lx==20000&&seen.ly==-20000&&seen.ry==30000&&seen.triggers==0x8040&&seen.connected);
    pad.buttons=padX;gate.filter(pad);pad.buttons=padA;CHECK(gate.filter(pad).buttons==padA);
    // View and Menu together belong to this app, until each is released. Either alone is the game's.
    pad.buttons=padView;CHECK(gate.filter(pad).buttons==padView);
    pad.buttons=padView|padMenu|padB;CHECK(gate.filter(pad).buttons==padB);
    pad.buttons=padMenu;CHECK(gate.filter(pad).buttons==0);
    pad.buttons=0;gate.filter(pad);pad.buttons=padMenu;CHECK(gate.filter(pad).buttons==padMenu);
    gate.close();CHECK(!gate.isOpen());
}
void store(const std::string& root) {
    const auto path=root+"/secret.bin";std::vector<unsigned char> out;
    CHECK(!secureStore::read(path.c_str(),out,64));
    CHECK(secureStore::write(path.c_str(),"first",5)&&secureStore::write(path.c_str(),"second",6));
    CHECK(secureStore::read(path.c_str(),out,64)&&out.size()==6&&!std::memcmp(out.data(),"second",6));
    CHECK(!secureStore::read(path.c_str(),out,3));
    CHECK(secureStore::remove(path.c_str())&&secureStore::remove(path.c_str())&&!secureStore::read(path.c_str(),out,64));
}
// pop() must write one stereo block and nothing more, open or not.
void audioBlock() {
    audio::Receiver receiver;std::int16_t block[512+64];
    for(int opened=0;opened<2;++opened) {
        if(opened)CHECK(receiver.open(2));
        std::fill(std::begin(block),std::end(block),std::int16_t(0x5a5a));receiver.pop(block);
        for(int i=0;i<512;++i)CHECK(block[i]==0);
        for(int i=512;i<512+64;++i)CHECK(block[i]==0x5a5a);
    }
    // Tightened 10 ms initial audio jitter buffer target (480 frames @ 48 kHz) still adapts on underrun.
    audio::PlayoutQueue queue;
    CHECK(queue.open(2)&&queue.target()==480);
    std::int16_t in[256*2],out[256*2];
    std::fill(std::begin(in),std::end(in),std::int16_t(1234));
    queue.push(in,256,2);queue.pop(out);CHECK(out[0]==0); // not yet primed (256 < 480+256)
    queue.push(in,256,2);queue.push(in,256,2); // 768 >= 736 -> primes
    queue.pop(out);CHECK(out[0]==1234);
    queue.pop(out);queue.pop(out); // drains 768 frames cleanly
    queue.pop(out);CHECK(queue.underruns()==1&&queue.target()==960); // underrun expands target by 10 ms
    // Sustained clean playout gently recovers the jitter target back to 10 ms.
    queue.push(in,256,2);queue.push(in,256,2);queue.push(in,256,2);queue.push(in,256,2);queue.push(in,256,2);
    for(unsigned i=0;i<audio::PlayoutQueue::recoverFrames/256+4;++i){queue.push(in,256,2);queue.pop(out);}
    CHECK(queue.target()==480);
}
void media() {
    FakeVideo video;FakeAudio audio;Media m(video,audio);
    const std::uint8_t idr[]={0,0,0,1,0x65,1,2,3},delta[]={0,0,0,1,0x41,1,2,3};
    CHECK(m.start(settingsFor(StreamProfile::native_1080),2));
    CHECK(!m.video(delta,sizeof(delta)));                    // nothing decodable before a keyframe
    CHECK(m.video(idr,sizeof(idr))&&m.video(delta,sizeof(delta)));
    CHECK(eventually([&]{return video.decoded==2;})&&m.frames==2&&m.decodedWidth==1920);
    video.fail=true;CHECK(m.video(delta,sizeof(delta)));
    CHECK(eventually([&]{return m.recoveryResets==1;}));video.fail=false;
    CHECK(!m.video(delta,sizeof(delta))&&m.video(idr,sizeof(idr))); // a decode error waits for the next keyframe
    CHECK(eventually([&]{return video.decoded==3;})&&video.flushed==2);
    m.stop();CHECK(video.closed);
}
// The connection that never talks to a server still exercises sockets, DTLS keys, SRTP and SCTP setup.
void sockets() {
    UdpSocket a{},b{};CHECK(udp_socket_open(&a,AF_INET,0)==0&&udp_socket_open(&b,AF_INET,0)==0);
    const auto began=opennow_clock_us();
    CHECK(udp_socket_wait(&a,1)==0);
    std::printf("1 ms socket wait took %.2f ms\n",(opennow_clock_us()-began)/1000.0);
    Address to{};addr_set_family(&to,AF_INET);CHECK(to.sin.sin_family==AF_INET&&to.sin6.sin6_family==AF_INET6);CHECK(addr_from_string("127.0.0.1",&to));addr_set_port(&to,a.bind_addr.port);
    const std::uint8_t text[]="hello";std::uint8_t in[64]{};Address from{};
    for(int i=0;i<3;++i)CHECK(udp_socket_sendto(&b,&to,text,sizeof(text))==sizeof(text));
    for(int i=0;i<3;++i){CHECK(udp_socket_wait(&a,500)==1);CHECK(udp_socket_recvfrom(&a,&from,in,sizeof(in))==sizeof(text));} // none lost
    CHECK(!std::strcmp(reinterpret_cast<char*>(in),"hello")&&udp_socket_wait(&a,1)==0);
    // A peer that has gone away must not break the socket (WSAECONNRESET on Windows).
    addr_set_port(&to,b.bind_addr.port);udp_socket_close(&b);
    udp_socket_sendto(&a,&to,text,sizeof(text));std::this_thread::sleep_for(std::chrono::milliseconds(20));
#ifdef _WIN32
    if(udp_socket_wait(&a,1)>0)CHECK(udp_socket_recvfrom(&a,&from,in,sizeof(in))==0);
#else
    int pipeFds[2]{-1,-1};CHECK(pipe(pipeFds)==0);
    const char wakeByte=1;CHECK(write(pipeFds[1],&wakeByte,1)==1);
    const auto wakeStart=opennow_clock_us();
    CHECK(udp_socket_wait_wake(&a,250,&pipeFds[0])==2);
    CHECK(opennow_clock_us()-wakeStart<100000);
    close(pipeFds[0]);close(pipeFds[1]);
#endif
    udp_socket_close(&a);
    CHECK(peer_init()==0);
    PeerConfiguration config{};config.video_codec=CODEC_H264;config.audio_codec=CODEC_OPUS;config.datachannel=DATA_CHANNEL_STRING;
    PeerConnection* pc=peer_connection_create(&config);CHECK(pc);
    PeerVideoRtpStats stats{};peer_connection_get_video_rtp_stats(pc,&stats);CHECK(stats.assembler_ready);
    peer_connection_destroy(pc);peer_deinit();
}
// An Ultimate-sized answer: many 60 FPS ultrawide profiles first, the 120 FPS ones last.
void plan() {
    std::string body=R"({"membershipTier":"ULTIMATE","features":{"resolutions":[)";
    for(int i=0;i<60;++i)body+=R"({"widthInPixels":)"+std::to_string(1280+i*32)+R"(,"heightInPixels":800,"framesPerSecond":60,"isEntitled":true},)";
    body+=R"({"widthInPixels":2560,"heightInPixels":1440,"framesPerSecond":120,"isEntitled":true},{"widthInPixels":3840,"heightInPixels":2160,"framesPerSecond":240,"isEntitled":false}]}})";
    Response r;r.status=200;r.body=body.data();r.length=body.size();Subscription s;
    CHECK(parseSubscription(r,s)&&s.profileCount==61&&subscriptionAllows(s,2560,1440,120)&&!subscriptionAllows(s,3840,2160,60));
}
void lifecycle() {
    FakeVideo video;FakeAudio audio;App app(video,audio,Device{});
    app.start();CHECK(eventually([&]{return app.snapshot().screen==Screen::signIn;}));
    app.back();app.launch(0,{});app.page(1);app.measureRegions();CHECK(eventually([&]{return !app.snapshot().measuring;})); // harmless while signed out
    app.shutdown();app.shutdown();
}
}
void preferences(const std::string& root) {
    const auto profile=[](std::initializer_list<Subscription::Profile> list){Subscription s;s.loaded=true;for(auto p:list)s.profiles[s.profileCount++]=p;return s;};
    const Limits s{{Console::seriesS,true},{}},x{{Console::seriesX,true},{}},sixty{{Console::seriesX,false},{}};
    const Limits basic{{Console::seriesX,true},profile({{1920,1080,60}})};
    const Preferences first;
    CHECK(!usesHevc(first)&&!unavailable(first,s)&&currentPreset(first,s)==Preset::compatible); // the proven stream is the default
    const auto bestS=presetFor(Preset::best,s,first),bestX=presetFor(Preset::best,x,first);
    CHECK(bestS.height==1440&&bestS.fps==60&&bestX.height==1440&&bestX.fps==120&&bestX.mbps==75&&usesHevc(bestS)&&usesHevc(bestX));
    CHECK(presetFor(Preset::best,sixty,first).fps==60&&presetFor(Preset::best,basic,first).height==1080);
    // The setting just changed wins.
    Preferences p;p.codec=CodecChoice::h264;change(p,Setting::frameRate,1,s,{});CHECK(p.fps==120&&p.codec==CodecChoice::automatic&&usesHevc(p));
    p=bestX;p.codec=CodecChoice::automatic;change(p,Setting::codec,1,x,{});CHECK(p.codec==CodecChoice::h264&&p.height==1080&&p.fps==60);
    p=first;change(p,Setting::frameRate,1,sixty,{});CHECK(p.fps==120);
    change(p,Setting::resolution,1,sixty,{});change(p,Setting::resolution,1,sixty,{});
    constrain(p,sixty);
    CHECK(p.height==2160&&p.fps==120&&p.mbps==100&&usesHevc(p)&&!unavailable(p,sixty));
    CHECK(streamSettings(p).engine==StreamEngine::classic&&streamSettings(p).width==3840);
    CHECK(settingHelp(Setting::frameRate,p,sixty).find("60 Hz")!=std::string::npos);
    change(p,Setting::resolution,-1,sixty,{});
    CHECK(p.height==1440&&p.fps==120&&streamSettings(p).engine==StreamEngine::automatic);
    // Native 1080p120 does not start, so it is not tried.
    p.height=1080;CHECK(streamSettings(p).engine==StreamEngine::webrtc&&settingHelp(Setting::engine,p,sixty).find("120 FPS")!=std::string::npos);
    p.fps=60;CHECK(streamSettings(p).engine==StreamEngine::automatic);p.height=1440;p.fps=120;
    // WebRTC only stops at 1440p, and choosing 4K wins over it.
    change(p,Setting::engine,1,sixty,{});CHECK(p.height==1440&&streamSettings(p).engine==StreamEngine::webrtc);
    change(p,Setting::resolution,1,sixty,{});CHECK(p.height==2160&&streamSettings(p).engine==StreamEngine::classic);
    change(p,Setting::engine,1,sixty,{});CHECK(p.height==1440&&p.mbps==75&&streamSettings(p).engine==StreamEngine::webrtc);
    CHECK(currentPreset(p,sixty)==Preset::custom&&presetFor(Preset::best,x,p).engine==EngineChoice::automatic);
    p.height=2160;CHECK(unavailable(p,sixty));constrain(p,sixty);CHECK(p.engine==EngineChoice::automatic);p.height=1440;
    // Distinct modes must never combine into a fictional 4K120 capability.
    Limits tv=sixty;
    const display::Mode uhd{3840,2160,59.94,true,false},fast{1920,1080,120},both{3840,2160,119.88,true,true};
    display::observe(tv.device,uhd,true);display::observe(tv.device,fast);
    CHECK(tv.device.outputHz==60&&tv.device.display4k&&tv.device.display120&&!tv.device.display4k120&&tv.device.displayHdr&&!tv.device.outputHdr);
    CHECK(usesHdr(first,tv.device)&&usesHevc(first,tv.device)&&streamSettings(first,tv.device).hdr());
    CHECK(!usesHdr(first,sixty.device)&&!streamSettings(first,sixty.device).hdr());
    {
        // HDR: Automatic / On / Off and H.264 interaction.
        Preferences h=first;
        change(h,Setting::hdr,1,tv,{});CHECK(h.hdr==HdrChoice::on&&usesHdr(h,sixty.device)&&streamSettings(h,sixty.device).hdr());
        change(h,Setting::hdr,1,tv,{});CHECK(h.hdr==HdrChoice::off&&!usesHdr(h,tv.device)&&!streamSettings(h,tv.device).hdr());
        change(h,Setting::hdr,1,tv,{});CHECK(h.hdr==HdrChoice::automatic&&usesHdr(h,tv.device));
        h.codec=CodecChoice::h264;h.hdr=HdrChoice::automatic;
        CHECK(!usesHdr(h,tv.device)&&!unavailable(h,tv));
        change(h,Setting::hdr,1,tv,{});CHECK(h.hdr==HdrChoice::on&&h.codec==CodecChoice::automatic);
        change(h,Setting::codec,1,tv,{});CHECK(h.codec==CodecChoice::h264&&h.hdr==HdrChoice::off);
        h.hdr=HdrChoice::on;CHECK(unavailable(h,tv)!=nullptr);constrain(h,tv);CHECK(h.codec==CodecChoice::automatic&&!unavailable(h,tv));
    }
    const auto quality=presetFor(Preset::best,tv,first);
    CHECK(quality.height==2160&&quality.fps==60&&quality.mbps==75);
    CHECK(display::rank(uhd,120,2160)>display::rank(fast,120,2160)&&display::rank(fast,120,1440)>display::rank(uhd,120,1440));
    CHECK(display::rank(both,120,2160)>display::rank(uhd,120,2160));
    CHECK(display::rank(uhd,60,1080,true)>0&&display::rank(fast,60,1080,true)<0);
    display::observe(tv.device,both,true);
    CHECK(tv.device.outputHz==120&&tv.device.display4k120&&tv.device.outputHdr);
    const auto native=presetFor(Preset::best,tv,first);
    CHECK(native.height==2160&&native.fps==120&&native.mbps==100);
    const Limits restricted{tv.device,profile({{3840,2160,60},{2560,1440,120}})};
    p=quality;change(p,Setting::frameRate,1,restricted,{});CHECK(p.fps==120&&p.height==1440);
    change(p,Setting::resolution,1,restricted,{});CHECK(p.fps==60&&p.height==2160);
    p=first;change(p,Setting::resolution,1,basic,{});CHECK(p.height==1080);
    // A plan with 120 FPS only at 1080p.
    const Limits mixed{{Console::seriesX,true},profile({{2560,1440,60},{1920,1080,120}})};
    p=first;p.height=1440;change(p,Setting::frameRate,1,mixed,{});CHECK(p.fps==120&&p.height==1080);
    change(p,Setting::resolution,1,mixed,{});CHECK(p.height==1440&&p.fps==60);
    const Limits hdrTv=tv;
    // Every reachable combination can be requested, on every console, display and plan.
    for(const auto* limits:{&s,&x,&sixty,&basic,&mixed,&restricted,&hdrTv})for(unsigned seed=1;seed<4000;++seed) {
        static Preferences walk;if(seed==1){walk=first;constrain(walk,*limits);}
        const unsigned r=seed*2654435761u;change(walk,static_cast<Setting>((r>>8)%static_cast<unsigned>(Setting::count)),(r>>20)&1?1:-1,*limits,{{"France 1",9}});
        CHECK(!unavailable(walk,*limits)&&validateSettings(streamSettings(walk,limits->device))==SettingsError::none);
    }
    const std::vector<Region> regions{{"France 1",9},{"US West",0}};
    p=first;change(p,Setting::region,1,s,regions);CHECK(p.region=="France 1");change(p,Setting::region,-1,s,regions);CHECK(p.region.empty());
    change(p,Setting::region,-1,s,regions);CHECK(p.region=="US West");
    CHECK(settingRows(p,s,regions).size()==static_cast<std::size_t>(Setting::count));
    CHECK(settingHelp(Setting::bitrate,first,s).find("13.5 GB")!=std::string::npos);
    const auto path=root+"/settings.txt";p.height=1440;p.fps=120;p.mbps=75;p.hdr=HdrChoice::on;p.deadzone=4;p.vibration=false;p.sync=SyncMode::vrr;p.engine=EngineChoice::webrtc;
    CHECK(first.sync==SyncMode::vsync);
    {
        Preferences t=first;
        change(t,Setting::sync,1,x,{});CHECK(t.sync==SyncMode::vsync120);
        change(t,Setting::sync,1,x,{});CHECK(t.sync==SyncMode::vrr);
        change(t,Setting::sync,1,x,{});CHECK(t.sync==SyncMode::vsync);
        // On a 60 Hz display, 120 Hz VSync is skipped and constrained back to VSync.
        change(t,Setting::sync,1,sixty,{});CHECK(t.sync==SyncMode::vrr);
        change(t,Setting::sync,1,sixty,{});CHECK(t.sync==SyncMode::vsync);
        t.sync=SyncMode::vsync120;constrain(t,sixty);CHECK(t.sync==SyncMode::vsync);
        // Without tearing support every mode waits for the TV, so VRR is not offered.
        const Limits fixed{{Console::seriesX,false,false},{}};
        change(t,Setting::sync,1,fixed,{});CHECK(t.sync==SyncMode::vsync);
        t.sync=SyncMode::vrr;constrain(t,fixed);CHECK(t.sync==SyncMode::vsync);
    }
    CHECK(savePreferences(path.c_str(),p)&&savePreferences(path.c_str(),p)&&loadPreferences(path.c_str(),x)==p);
    CHECK(loadPreferences(path.c_str(),basic).height==1080);
    CHECK(savePreferences(path.c_str(),native)&&loadPreferences(path.c_str(),sixty)==native);
    // Legacy tearing=1 preference migrates cleanly to SyncMode::vrr.
    { std::FILE* f=std::fopen(path.c_str(),"wb");std::fputs("tearing=1\n",f);std::fclose(f); }
    CHECK(loadPreferences(path.c_str(),x).sync==SyncMode::vrr&&loadPreferences(path.c_str(),x).engine==EngineChoice::automatic);
    std::FILE* f=std::fopen(path.c_str(),"wb");std::fputs("height=99999\nfps=-3\nmbps=junk\ncodec=9\nhdr=9\nengine=7\nregion=../../x\nnonsense\n",f);std::fclose(f);
    CHECK(loadPreferences(path.c_str(),x)==first);
    std::remove(path.c_str());CHECK(loadPreferences(path.c_str(),x)==first);
}
void catalogAndFavorites() {
    CHECK(ownedLibraryStatus("MANUAL")&&ownedLibraryStatus("PLATFORM_SYNC")&&ownedLibraryStatus("IN_LIBRARY"));
    CHECK(ownedLibraryStatus("OWNED")&&ownedLibraryStatus("PARTIAL_OWNED")&&ownedLibraryStatus("SELECTED"));
    CHECK(!ownedLibraryStatus("")&&!ownedLibraryStatus("NOT_OWNED")&&!ownedLibraryStatus("NONE")&&!ownedLibraryStatus("UNKNOWN"));
    // parseCatalog extracts appId, library.favorited, selected variant, and KEY_IMAGE/MARQUEE_HERO_IMAGE fallbacks.
    {
        std::string body=R"({"data":{"apps":{"pageInfo":{"hasNextPage":true,"endCursor":"c1"},"items":[
            {"id":"app-100","title":"Starfield","library":{"favorited":true},
             "images":{"KEY_IMAGE":"https://img.nvidiagrid.net/apps/s/key.jpg","MARQUEE_HERO_IMAGE":"https://img.nvidiagrid.net/apps/s/marquee.jpg"},
             "variants":[
                {"id":"1001","appStore":"Steam","gfn":{"library":{"status":"NOT_OWNED","selected":false}}},
                {"id":"1002","appStore":"Xbox","gfn":{"library":{"status":"PLATFORM_SYNC","selected":true}}}
             ]}
        ]}}})";
        Response r{200,body.data(),body.size()};
        auto lib=std::make_unique<CloudView>(),all=std::make_unique<CloudView>();char cur1[128]{},cur2[128]{};
        CHECK(parseCatalog(r,*lib,cur1,sizeof(cur1),true));
        CHECK(lib->count==1&&std::string_view(lib->games[0].id)=="1002"&&std::string_view(lib->games[0].appId)=="app-100");
        CHECK(lib->games[0].owned&&lib->games[0].selected&&lib->games[0].favorite);
        CHECK(std::string_view(lib->games[0].art)=="https://img.nvidiagrid.net/apps/s/key.jpg");
        CHECK(std::string_view(lib->games[0].hero)=="https://img.nvidiagrid.net/apps/s/marquee.jpg");
        CHECK(lib->hasNext&&std::string_view(cur1)=="c1");
        CHECK(parseCatalog(r,*all,cur2,sizeof(cur2),false));
        CHECK(all->count==2&&!all->games[0].owned&&all->games[0].favorite&&all->games[1].owned&&all->games[1].selected);
    }
    // parseFavorites parses FAVORITES panel GameItems, skips other typenames/panels, deduplicates across sections, and accepts empty panels.
    {
        std::string body=R"({"data":{"panels":[
            {"id":"p0","name":"MAIN","sections":[{"id":"s0","title":"Main","items":[
                {"__typename":"GameItem","app":{"id":"app-other","title":"Ignored","variants":[{"id":"99","appStore":"Steam"}]}}
            ]}]},
            {"id":"p1","name":"FAVORITES","sections":[
                {"id":"s1","title":"Favorites","items":[
                    {"__typename":"MarketingItem","id":"promo"},
                    {"__typename":"GameItem","app":{"id":"app-fav","title":"Hades II",
                        "images":{"GAME_BOX_ART":"https://img.nvidiagrid.net/apps/h/box.jpg","HERO_IMAGE":"https://img.nvidiagrid.net/apps/h/hero.jpg"},
                        "variants":[
                            {"id":"2001","appStore":"Steam","gfn":{"library":{"status":"MANUAL","selected":true}}},
                            {"id":"2002","appStore":"Epic Games Store","gfn":{"library":{"status":"NOT_OWNED","selected":false}}}
                        ]}}
                ]},
                {"id":"s2","title":"More","items":[
                    {"__typename":"GameItem","app":{"id":"app-fav","title":"Hades II",
                        "variants":[{"id":"2001","appStore":"Steam","gfn":{"library":{"status":"MANUAL","selected":true}}}]}}
                ]}
            ]}
        ]}})";
        Response r{200,body.data(),body.size()};
        auto fav=std::make_unique<CloudView>();
        CHECK(parseFavorites(r,*fav)&&fav->state==CloudState::catalog&&!fav->hasNext&&fav->count==2);
        CHECK(std::string_view(fav->games[0].appId)=="app-fav"&&std::string_view(fav->games[0].id)=="2001"&&fav->games[0].owned&&fav->games[0].selected&&fav->games[0].favorite);
        CHECK(std::string_view(fav->games[1].id)=="2002"&&!fav->games[1].owned&&fav->games[1].favorite);
        std::string empty=R"({"data":{"panels":[]}})";
        Response re{200,empty.data(),empty.size()};
        CHECK(parseFavorites(re,*fav)&&fav->state==CloudState::catalog&&fav->count==0&&!fav->hasNext);
        std::string err=R"({"errors":[{"message":"bad"}],"data":{"panels":[]}})";
        Response rerr{200,err.data(),err.size()};
        CHECK(!parseFavorites(rerr,*fav));
    }
    // Cloud::loadFavorites, loadPage(library), and setFavorite send exact GraphQL operations and keep caches synced.
    {
        struct Mock {
            std::string reply,lastQuery,lastFavAppId;
            bool sawLibraryFilter=false,sawFavoritesPanel=false,failMutation=false,mismatchId=false;
            static Response request(void* ctx,const char*,const char* url,const char* body,const char*,const char*) {
                auto& m=*static_cast<Mock*>(ctx);
                auto json=[&](std::string text,long status=200){m.reply=std::move(text);return Response{status,m.reply.data(),m.reply.size()};};
                const std::string_view u(url),b(body?body:"");
                if(u.ends_with("/serviceUrls"))return json(R"({"gfnServiceInfo":{"gfnServiceEndpoints":[{"idpId":"PDiAhv2kJTFeQ7WOPqiQ2tRZ7lGhR2X11dXvM4TZSxg","streamingServiceUrl":"https://test.geforcenow.com/"}]}})");
                if(u.ends_with("/serverInfo"))return json(R"({"requestStatus":{"statusCode":1,"serverId":"NP-TEST-01"}})");
                if(u.ends_with("/graphql")) {
                    m.lastQuery=std::string(b);
                    if(b.find("GetLibraryApps")!=b.npos) {
                        m.sawLibraryFilter=b.find(R"("notEquals":"NOT_OWNED")")!=b.npos&&b.find("library{favorited}")!=b.npos;
                        return json(R"({"data":{"apps":{"pageInfo":{"hasNextPage":false,"endCursor":""},"items":[
                            {"id":"app-lib","title":"Cyberpunk 2077","library":{"favorited":false},
                             "variants":[{"id":"3001","appStore":"GOG","gfn":{"library":{"status":"MANUAL","selected":true}}}]}
                        ]}}})");
                    }
                    if(b.find("GetGameSection")!=b.npos) {
                        m.sawFavoritesPanel=b.find(R"("FAVORITES")")!=b.npos;
                        return json(R"({"data":{"panels":[{"id":"fav","name":"FAVORITES","sections":[{"id":"s1","title":"Favorites","items":[
                            {"__typename":"GameItem","app":{"id":"app-old","title":"Control","variants":[{"id":"4001","appStore":"Epic Games Store","gfn":{"library":{"status":"PLATFORM_SYNC","selected":true}}}]}}
                        ]}]}]}})");
                    }
                    if(b.find("AddFavoriteApp")!=b.npos) {
                        if(m.failMutation)return json(R"({"errors":[{"message":"denied"}]})");
                        m.lastFavAppId=b.find("app-lib")!=b.npos?"app-lib":"other";
                        return json(m.mismatchId?R"({"data":{"addFavoriteApp":{"app":{"id":"wrong-id"}}}})":R"({"data":{"addFavoriteApp":{"app":{"id":"app-lib"}}}})");
                    }
                    if(b.find("RemoveFavoriteApp")!=b.npos) {
                        if(m.failMutation)return {503};
                        return json(R"({"data":{"removeFavoriteApp":{"app":{"id":"app-lib"}}}})");
                    }
                }
                return {404};
            }
        } mock;
        Cloud cloud(Mock::request,&mock);
        cloud.loadPage(CatalogSource::library,0,"jwt","dev");
        CHECK(mock.sawLibraryFilter&&cloud.library().count==1&&!cloud.library().games[0].favorite);
        cloud.loadFavorites("jwt","dev");
        CHECK(mock.sawFavoritesPanel&&cloud.favorites().count==1&&std::string_view(cloud.favorites().games[0].appId)=="app-old");
        // Failed or mismatched mutation leaves caches unchanged.
        mock.failMutation=true;
        CHECK(!cloud.setFavorite("app-lib",true,"jwt","dev")&&!cloud.library().games[0].favorite&&cloud.favorites().count==1);
        mock.failMutation=false;mock.mismatchId=true;
        CHECK(!cloud.setFavorite("app-lib",true,"jwt","dev")&&!cloud.library().games[0].favorite&&cloud.favorites().count==1);
        mock.mismatchId=false;
        // Successful AddFavoriteApp updates both library_ and favorites_.
        CHECK(cloud.setFavorite("app-lib",true,"jwt","dev")&&mock.lastFavAppId=="app-lib");
        CHECK(cloud.library().games[0].favorite&&cloud.favorites().count==2&&std::string_view(cloud.favorites().games[0].appId)=="app-lib");
        // Successful RemoveFavoriteApp removes from favorites_ and clears library_ flag.
        CHECK(cloud.setFavorite("app-lib",false,"jwt","dev"));
        CHECK(!cloud.library().games[0].favorite&&cloud.favorites().count==1&&std::string_view(cloud.favorites().games[0].appId)=="app-old");
    }
}
void lanKeyboardAndMouse() {
    // 1. KbmWireRelay -> classic::input::Codec: routes mouse moves over partial SID 6 and keys/buttons/wheel over reliable SID 0,
    //    and releases every held key and mouse button on cancel or final=true.
    {
        InputQueue q;
        KbmWireRelay relay(100);
        q.move(10, -4);
        q.move(5, 2); // coalesced into (15, -2)
        q.button(1, true);
        q.button(1, true); // duplicate ignored
        q.wheel(0, 120);
        q.keyState({0x57, 0x11, 0}, true);  // W down
        q.keyState({0x57, 0x11, 0}, true);  // duplicate ignored
        std::vector<wire::Bytes> packets;
        CHECK(relay.drain(q, 1000, 3, false, packets) == 4 && packets.size() == 4);
        CHECK(relay.heldKeys() == 1 && relay.heldMouseButtons() == (1u << 1));

        classic::input::Codec codec;
        std::vector<classic::input::Encoded> encoded;
        for (const auto& p : packets) {
            CHECK(codec.encode(p.data(), p.size(), 1000, encoded) == classic::input::Error::none);
        }
        CHECK(encoded.size() == 4);
        CHECK(encoded[0].type == classic::input::typeMouseRelative && encoded[0].route == classic::input::Route::controlPartial);
        CHECK(encoded[1].type == classic::input::typeMouseButtonDown && encoded[1].route == classic::input::Route::controlReliable);
        CHECK(encoded[2].type == classic::input::typeMouseWheel && encoded[2].route == classic::input::Route::controlReliable);
        CHECK(encoded[3].type == classic::input::typeKeyDown && encoded[3].route == classic::input::Route::controlReliable);

        // final=true releases both W and Left Mouse cleanly.
        packets.clear();
        CHECK(relay.drain(q, 2000, 3, true, packets) == 2 && packets.size() == 2);
        CHECK(relay.heldKeys() == 0 && relay.heldMouseButtons() == 0);
        encoded.clear();
        for (const auto& p : packets) {
            CHECK(codec.encode(p.data(), p.size(), 2000, encoded) == classic::input::Error::none);
        }
        CHECK(encoded.size() == 2 && encoded[0].type == classic::input::typeKeyUp && encoded[1].type == classic::input::typeMouseButtonUp);
    }

    // 2. AEAD packet sealing/opening, tamper detection, and 64-packet sliding replay window.
    {
        std::uint8_t salt[16]{1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
        std::uint8_t nonce[16]{16,15,14,13,12,11,10,9,8,7,6,5,4,3,2,1};
        std::uint8_t key1[32]{}, key2[32]{};
        lan::deriveSessionKey("4829", salt, nonce, key1);
        lan::deriveSessionKey("4828", salt, nonce, key2);
        CHECK(std::memcmp(key1, key2, 32) != 0);

        lan::LanEvent in[2]{};
        in[0] = {lan::EventKind::mouseMove, 0, 0, 0, static_cast<std::uint16_t>(-12), static_cast<std::uint16_t>(34)};
        in[1] = {lan::EventKind::keyState, 1, modifierShift, 0, 0x41, 0x1E};
        std::uint8_t pkt[256]{};
        const std::size_t n = lan::sealInputPacket(key1, 0x12345678u, 7, in, 2, pkt, sizeof(pkt));
        CHECK(n == 20 + 16 + 16);

        lan::LanEvent out[lan::maxEventsPerPacket]{};
        std::uint64_t seq = 0;
        std::size_t cnt = 0;
        CHECK(lan::openInputPacket(key1, 0x12345678u, pkt, n, seq, out, cnt));
        CHECK(seq == 7 && cnt == 2 && static_cast<std::int16_t>(out[0].a) == -12 && static_cast<std::int16_t>(out[0].b) == 34);
        CHECK(out[1].kind == lan::EventKind::keyState && out[1].down == 1 && out[1].modifiers == modifierShift && out[1].a == 0x41 && out[1].b == 0x1E);

        // Wrong key or wrong token or flipped byte must fail authentication.
        CHECK(!lan::openInputPacket(key2, 0x12345678u, pkt, n, seq, out, cnt));
        CHECK(!lan::openInputPacket(key1, 0x12345679u, pkt, n, seq, out, cnt));
        pkt[n - 1] ^= 0x01;
        CHECK(!lan::openInputPacket(key1, 0x12345678u, pkt, n, seq, out, cnt));
        pkt[n - 1] ^= 0x01;
        pkt[22] ^= 0x80;
        CHECK(!lan::openInputPacket(key1, 0x12345678u, pkt, n, seq, out, cnt));

        lan::ReplayWindow rw;
        CHECK(!rw.accept(0));
        CHECK(rw.accept(1) && !rw.accept(1));
        CHECK(rw.accept(10) && rw.accept(5) && !rw.accept(5));
        CHECK(rw.accept(80) && !rw.accept(16) && rw.accept(17));
    }

    // 3. Real loopback UDP end-to-end: discovery, wrong-PIN auto-rotation, encrypted events, forwarding gate, RTT ping, and clean disconnect.
    {
        InputQueue q;
        std::atomic_uint wakes{0}, statusUpdates{0};
        lan::Receiver rx;
        CHECK(rx.start(0, "Xbox Series X", q,
                       [](void* p) noexcept { static_cast<std::atomic_uint*>(p)->fetch_add(1, std::memory_order_relaxed); }, &wakes,
                       [](void* p) noexcept { static_cast<std::atomic_uint*>(p)->fetch_add(1, std::memory_order_relaxed); }, &statusUpdates));
        const std::uint16_t port = rx.boundPort();
        CHECK(port != 0 && rx.running());
        const auto s0 = rx.status();
        CHECK(s0.enabled && !s0.connected && s0.pin.size() == 4);

        std::vector<lan::DiscoveredConsole> found;
        CHECK(lan::Sender::discover(found, 500, port, "127.0.0.1") && found.size() == 1);
        CHECK(found[0].name == "Xbox Series X" && found[0].port == port && !found[0].busy);

        // 5 wrong PIN attempts must fail and automatically rotate the PIN.
        const std::string wrongPin = (s0.pin == "0000") ? "9999" : "0000";
        for (int attempt = 0; attempt < 5; ++attempt) {
            lan::Sender bad;
            std::string err;
            CHECK(!bad.connect("127.0.0.1", port, wrongPin, "Intruder", 400, &err));
        }
        const auto sAfterWrong = rx.status();
        CHECK(sAfterWrong.enabled && !sAfterWrong.connected && sAfterWrong.pin.size() == 4);

        // Connect with the current valid PIN.
        lan::Sender tx;
        std::string err;
        CHECK(tx.connect("127.0.0.1", port, sAfterWrong.pin, "MacBook-Pro", 800, &err));
        CHECK(eventually([&] { const auto st = rx.status(); return st.connected && st.peerName == "MacBook-Pro"; }));

        // Measure encrypted loopback RTT.
        double rttMs = -1;
        CHECK(tx.ping(500, rttMs) && rttMs >= 0.0 && rttMs < 50.0);
        std::printf("encrypted LAN KBM loopback RTT: %.3f ms\n", rttMs);

        // With forwarding off, events stay authenticated (connection alive) but do NOT enter the game queue.
        rx.setForwarding(false);
        CHECK(tx.sendMouseMove(25, -10));
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        CHECK(q.size() == 0 && rx.status().connected);

        // Enable forwarding -> events arrive immediately and wake the stream!
        rx.setForwarding(true);
        const unsigned wakesBefore = wakes.load();
        CHECK(tx.sendMouseMove(12, -8));
        CHECK(tx.sendMouseButton(1, true));
        CHECK(tx.sendMouseWheel(0, 120));
        CHECK(tx.sendKey(0x41, 0x1E, modifierCtrl, true));
        CHECK(eventually([&] { return q.size() == 4 && wakes.load() > wakesBefore; }));

        KbmWireRelay relay(100);
        std::vector<wire::Bytes> wirePackets;
        CHECK(relay.drain(q, 5000, 3, false, wirePackets) == 4 && relay.heldKeys() == 1 && relay.heldMouseButtons() == (1u << 1));

        // Disabling forwarding (e.g., opening Quick Menu) immediately cancels/releases all held keys & buttons.
        rx.setForwarding(false);
        wirePackets.clear();
        CHECK(relay.drain(q, 6000, 3, false, wirePackets) == 2 && relay.heldKeys() == 0 && relay.heldMouseButtons() == 0);

        // Clean disconnect notifies receiver immediately.
        tx.disconnect();
        CHECK(eventually([&] { return !rx.status().connected; }));
        rx.stop();
        CHECK(!rx.running() && !rx.status().enabled);
    }
}
int main() {
    const auto root=(std::filesystem::temp_directory_path()/"opennow-core-test").string();
    std::filesystem::create_directories(root);
    opennow_set_paths(root.c_str(),"core/assets");opennow_open_log("test.log",1);
    concurrentReplies();concurrentTls();signInRetries();libraryNavigation();gamepad();padGate();store(root);audioBlock();media();preferences(root);catalogAndFavorites();lanKeyboardAndMouse();sockets();plan();lifecycle();
    std::puts("core tests passed");
}
