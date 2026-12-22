// SPDX-License-Identifier: GPL-3.0-or-later
// Checks for the code this port adds or changes. Upstream's own tests cover the rest.
#include "app.hpp"
#include "platform.h"
#include "secure_store.hpp"
#include "stream/input_wire.hpp"
extern "C" {
#include "peer.h"
#include "socket.h"
}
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
void gamepad() {
    CHECK(stick(0.04,0,5)==std::pair(std::int16_t(0),std::int16_t(0)));
    CHECK(stick(1,0,5).first==32767&&stick(0,-1,5).second==-32767&&stick(0,1,5).second==32767);
    CHECK(trigger(0)==0&&trigger(1)==255&&trigger(2)==255);
    GamepadState s;s.connected=true;s.buttons=padA;s.triggers=trigger(1)<<8;
    const auto wire=wire::gamepad(s,2,0);
    CHECK(wire.size()==38&&wire[0]==12&&wire[13]==0x10&&wire[15]==0xff);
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
#endif
    udp_socket_close(&a);
    CHECK(peer_init()==0);
    PeerConfiguration config{};config.video_codec=CODEC_H264;config.audio_codec=CODEC_OPUS;config.datachannel=DATA_CHANNEL_STRING;
    PeerConnection* pc=peer_connection_create(&config);CHECK(pc);
    PeerVideoRtpStats stats{};peer_connection_get_video_rtp_stats(pc,&stats);CHECK(stats.assembler_ready);
    peer_connection_destroy(pc);peer_deinit();
}
void lifecycle() {
    FakeVideo video;FakeAudio audio;App app(video,audio,settingsFor(StreamProfile::native_1080));
    app.start();CHECK(eventually([&]{return app.snapshot().screen==Screen::signIn;}));
    app.back();app.launch(0);app.page(1); // harmless while signed out
    app.shutdown();app.shutdown();
}
}
int main() {
    const auto root=(std::filesystem::temp_directory_path()/"opennow-core-test").string();
    std::filesystem::create_directories(root);
    opennow_set_paths(root.c_str(),"core/assets");opennow_open_log("test.log",1);
    gamepad();store(root);audioBlock();media();sockets();lifecycle();
    std::puts("core tests passed");
}
