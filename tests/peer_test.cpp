// SPDX-License-Identifier: GPL-3.0-or-later
// Two peers in one process connect over real UDP sockets: ICE, DTLS with fingerprint checks, SCTP.
// Then the same with a wrong fingerprint, which must never connect.
#include "platform.h"
extern "C" {
#include "peer.h"
}
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <filesystem>
#include <fstream>
#include <iterator>
#define CHECK(x) do{if(!(x)){std::fprintf(stderr,"%s:%d: %s\n",__FILE__,__LINE__,#x);std::exit(1);}}while(0)
namespace {
struct Side {
    PeerConnection* pc=nullptr;std::string candidates,received;bool channelClosed=false;
    explicit Side() {
        PeerConfiguration config{};config.video_codec=CODEC_H264;config.audio_codec=CODEC_OPUS;config.datachannel=DATA_CHANNEL_STRING;config.user_data=this;
        pc=peer_connection_create(&config);CHECK(pc);
        peer_connection_onicecandidate(pc,[](char* sdp,void* self){static_cast<Side*>(self)->candidates=sdp?sdp:"";});
        peer_connection_ondatachannel(pc,[](char* data,std::size_t size,void* self,std::uint16_t){static_cast<Side*>(self)->received.assign(data,size);},nullptr,[](void* self){static_cast<Side*>(self)->channelClosed=true;});
    }
    ~Side() {destroy();}
    void destroy() {if(pc)peer_connection_destroy(pc);pc=nullptr;}
    bool completed() const {return peer_connection_get_state(pc)==PEER_CONNECTION_COMPLETED;}
};
void addCandidates(Side& to,const std::string& sdp) {
    for(std::size_t at=0;(at=sdp.find("a=candidate:",at))!=std::string::npos;) {
        const auto end=sdp.find_first_of("\r\n",at);std::string line=sdp.substr(at,end-at);
        CHECK(peer_connection_add_ice_candidate(to.pc,line.data())>=0);at=end;
    }
}
bool connect(bool tamper) {
    Side server,client; // the server offers, as NVIDIA does
    std::string offer=peer_connection_create_offer(server.pc);
    if(tamper) {
        const auto at=offer.find("a=fingerprint:sha-256 ");CHECK(at!=std::string::npos);
        char& digit=offer[at+22];digit=digit=='0'?'1':'0';
    }
    peer_connection_set_remote_description(client.pc,offer.c_str(),SDP_TYPE_OFFER);
    const std::string answer=peer_connection_create_answer(client.pc);
    peer_connection_set_remote_description(server.pc,answer.c_str(),SDP_TYPE_ANSWER);
    addCandidates(client,offer+server.candidates);addCandidates(server,answer+client.candidates);
    const auto deadline=opennow_clock_us()+(tamper?4000000:15000000);
    bool opened=false;
    while(opennow_clock_us()<deadline) {
        peer_connection_loop(server.pc);peer_connection_loop(client.pc);
        if(!client.completed())continue;
        if(!opened)opened=peer_connection_create_datachannel_sid(client.pc,DATA_CHANNEL_RELIABLE,0,0,const_cast<char*>("input_channel_v1"),const_cast<char*>(""),0)>=0;
        if(opened&&peer_connection_datachannel_is_open(client.pc,0)&&server.received.empty()) {
            char text[]="ping";peer_connection_datachannel_send_binary_sid(client.pc,text,4,0);
        }
        if(server.received!="ping")continue;
        // The server leaves first, as it does when the user quits a game. The client must notice and then close cleanly.
        server.destroy();
        while(opennow_clock_us()<deadline&&client.completed()&&!client.channelClosed)peer_connection_loop(client.pc);
        CHECK(!client.completed()||client.channelClosed);
        return true;
    }
    std::printf("client state %s, server state %s\n",peer_connection_state_to_string(peer_connection_get_state(client.pc)),peer_connection_state_to_string(peer_connection_get_state(server.pc)));
    return false;
}
}
int main() {
    opennow_open_log("peer-test.log",1);
    CHECK(peer_init()==0);
    CHECK(connect(false));std::puts("connected and exchanged data");
    CHECK(!connect(true));std::puts("wrong fingerprint refused");
    peer_deinit();
    opennow_close_log();
    CHECK(std::filesystem::file_size("peer-test.log")<65536);
    std::ifstream file("peer-test.log");
    const std::string log((std::istreambuf_iterator<char>(file)),{});
    CHECK(log.find("DTLS certificate fingerprint mismatch")!=std::string::npos);
}
