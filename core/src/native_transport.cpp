// SPDX-License-Identifier: GPL-3.0-or-later
#include "native_transport.hpp"
#include "platform.h"
#include "cloud_endpoint.hpp"
#include <chrono>
#include <thread>
extern "C" {
#include "socket.h"
}
namespace opennow {
namespace {
// The NVST engine uses host byte order. libpeer also handles Winsock startup,
// ICMP resets and high-resolution waits on Xbox.
int bindUdp(void*,std::uint16_t port) {
    UdpSocket s{};
    return udp_socket_open(&s,AF_INET,port)==0?s.fd:-1;
}
std::uint16_t localPort(void*,int fd) {
    sockaddr_in a{};socklen_t size=sizeof(a);
    return getsockname(fd,reinterpret_cast<sockaddr*>(&a),&size)==0?ntohs(a.sin_port):0;
}
bool route(void*,const char* peer,char* local,std::size_t size) {
    UdpSocket s{};
    if(udp_socket_open(&s,AF_INET,0)!=0)return false;
    sockaddr_in dst{},src{};dst.sin_family=AF_INET;dst.sin_port=htons(9);
    socklen_t length=sizeof(src);
    const bool ok=inet_pton(AF_INET,peer,&dst.sin_addr)==1&&
        connect(s.fd,reinterpret_cast<sockaddr*>(&dst),sizeof(dst))==0&&
        getsockname(s.fd,reinterpret_cast<sockaddr*>(&src),&length)==0&&src.sin_addr.s_addr&&
        inet_ntop(AF_INET,&src.sin_addr,local,size);
    udp_socket_close(&s);
    return ok;
}
bool sendUdp(void*,int fd,const std::uint8_t* data,std::size_t n,std::uint32_t ip,std::uint16_t port) {
    UdpSocket s{fd,{}};Address to{};to.family=AF_INET;to.sin.sin_addr.s_addr=htonl(ip);to.sin.sin_port=htons(port);
    return port&&publicCloudIpv4(reinterpret_cast<const unsigned char*>(&to.sin.sin_addr))&&
        n<=65535&&udp_socket_sendto(&s,&to,data,static_cast<int>(n))==static_cast<int>(n);
}
long receiveUdp(void* p,int fd,std::uint8_t* data,std::size_t n,std::uint32_t& ip,std::uint16_t& port,unsigned timeout) {
    UdpSocket s{fd,{}};s.bind_addr.family=AF_INET;
    auto* transport=static_cast<NativeTransport*>(p);
    void* wake=timeout&&transport?transport->wakeHandle():nullptr;
    const int ready=udp_socket_wait_wake(&s,static_cast<int>(timeout),wake);
    if(ready==2){if(transport)transport->consumeWake();return 0;}
    if(ready<=0)return ready;
    Address from{};
    const int bytes=udp_socket_recvfrom(&s,&from,data,static_cast<int>(n));
    if(bytes>0){ip=ntohl(from.sin.sin_addr.s_addr);port=from.port;}
    return bytes;
}
void closeUdp(void*,int fd){UdpSocket s{fd,{}};udp_socket_close(&s);}
}
NativeTransport::~NativeTransport(){if(started_)media_.stop();}
void NativeTransport::attach(classic::Environment& env) {
    env_=&env;
    env.level=4;env.streamMs=0;
    env.clock=[](void*)->std::uint64_t{return opennow_clock_us();};
    env.udp={this,bindUdp,localPort,route,sendUdp,receiveUdp,closeUdp};
    env.rtsp.context=this;
    env.rtsp.open=[](void* p,const char* url,const char* session,char*,std::size_t) {
        auto& t=self(p);
        t.socket_=std::make_unique<WebSocketClient>(url);
        t.socket_->set_custom_headers({std::string("x-nv-sessionid: ")+session,"content-length: 0"});
        t.socket_->set_max_incoming_message(4*1024*1024);
        t.socket_->set_on_message([&t](const std::string& m){
            if(t.inbox_.size()+m.size()>8*1024*1024)t.overflow_=true;
            else t.inbox_+=m;
        });
        return t.socket_->connect();
    };
    env.rtsp.send=[](void* p,const std::string& message) {
        auto& s=*self(p).socket_;s.send_message(message);return s.is_connected();
    };
    env.rtsp.receive=[](void* p,std::string& buffer,unsigned timeout) {
        auto& t=self(p);
        const auto until=opennow_clock_us()+timeout*1000ull;
        for(;;) {
            t.socket_->poll();
            if(t.overflow_||buffer.size()+t.inbox_.size()>8*1024*1024)return false;
            if(!t.inbox_.empty()){buffer+=t.inbox_;t.inbox_.clear();return true;}
            if(!t.socket_->is_connected()||t.env_->cancelled(t.env_->cancelContext))return false;
            if(opennow_clock_us()>=until)return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    env.rtsp.close=[](void* p){self(p).socket_.reset();};
    env.rtsp.ping=[](void* p){return self(p).socket_->send_ping(nullptr,0);};
    env.sink.context=this;
    env.sink.start=[](void* p,bool hevc,bool hdr,unsigned w,unsigned h,unsigned fps) {
        auto& t=self(p);auto& s=t.settings_;
        if((hdr&&(!s.hdr()||!hevc))||w>unsigned(s.width)||h>unsigned(s.height)||fps>unsigned(s.fps)||
           (!hevc&&(h>1080||fps>60)))return false;
        s.width=w;s.height=h;s.fps=fps;
        s.mode=hevc?(hdr?VideoMode::hevcMain10HdrHardware:VideoMode::hevcMain10SdrHardware):VideoMode::h264Hardware;
        t.started_=t.media_.start(s,2);
        return t.started_;
    };
    env.sink.frame=[](void* p,const std::uint8_t* data,std::size_t n,bool){return self(p).media_.video(data,n);};
    env.sink.stats=[](void* p,classic::stream::SinkStats& s) {
        auto& m=self(p).media_;
        s.decoded=m.frames;s.presented=m.presented;s.idr=m.idrFrames;s.error=m.decodeError;
        s.width=m.decodedWidth;s.height=m.decodedHeight;s.queueDrops=m.queueDrops;s.queueDepth=m.queueDepth();
        s.recoveryResets=m.recoveryResets;s.dropped=m.queueDrops+m.corruptFrames;
        s.hdr=m.presented?(m.actualHdr.load()?1:0):-1;
        s.audioPackets=m.audioPackets;s.audioErrors=m.audioErrors;s.audioSamples=m.audioSamples;
        s.audioUnderruns=m.audioUnderruns;s.audioConcealed=m.audioConcealed;s.audioChannels=m.audioChannels;
        s.audioQueue=m.audioQueueFrames;
    };
    env.sink.audioStart=[](void* p,int payload,int red,unsigned channels) {
        audio::Format f;f.payload=payload;f.redPayload=red;f.channels=2;f.streams=1;f.coupled=1;f.mapping={0,1};
        return channels==2&&self(p).media_.configureAudio(f);
    };
    env.sink.audio=[](void* p,const std::uint8_t* data,std::size_t n,std::uint16_t seq,std::uint8_t pt,std::uint32_t stamp) {
        self(p).media_.audio(data,n,seq,pt,stamp);
    };
    env.sink.stop=[](void* p){auto& t=self(p);t.started_=false;t.media_.stop();};
}
}
