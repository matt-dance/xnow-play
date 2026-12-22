// SPDX-License-Identifier: GPL-3.0-or-later
// Command line client for proving sign-in, launch, transport and audio without an Xbox.
// Writes the received H.264 to a file; it does not decode or display video.
#include "app.hpp"
#include "platform.h"
#include "vendor/qrcodegen.h"
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <vector>
#ifndef _WIN32
#include <sys/stat.h>
#endif
using namespace opennow;
namespace {
volatile std::sig_atomic_t interrupted=0;
class FileVideo final:public VideoSink {
public:
    explicit FileVideo(std::string path):path_(std::move(path)){}
    bool open(const StreamSettings& s) override {settings_=s;file_=std::fopen(path_.c_str(),"wb");return file_!=nullptr;}
    DecodeResult decode(const std::uint8_t* d,std::size_t n) override {
        return {std::fwrite(d,1,n,file_)==n,1,settings_.width,settings_.height,0};
    }
    void flush() override {}
    void close() override {if(file_)std::fclose(file_);file_=nullptr;}
private:
    std::string path_;std::FILE* file_=nullptr;StreamSettings settings_;
};
class FileAudio final:public AudioSink {
public:
    explicit FileAudio(std::string path):path_(std::move(path)){}
    bool start(audio::Receiver& receiver) override {
        file_=std::fopen(path_.c_str(),"wb");if(!file_)return false;
        running_=true;
        thread_=std::thread([this,&receiver]{
            std::int16_t block[256*2];auto due=std::chrono::steady_clock::now();
            while(running_){receiver.pop(block);std::fwrite(block,4,256,file_);due+=std::chrono::microseconds(5333);std::this_thread::sleep_until(due);}
        });
        return true;
    }
    void stop() override {running_=false;if(thread_.joinable())thread_.join();if(file_)std::fclose(file_);file_=nullptr;}
private:
    std::string path_;std::FILE* file_=nullptr;std::thread thread_;std::atomic_bool running_{false};
};
void printQr(const std::string& text) {
    std::vector<std::uint8_t> qr(qrcodegen_BUFFER_LEN_MAX),temp(qrcodegen_BUFFER_LEN_MAX);
    if(!qrcodegen_encodeText(text.c_str(),temp.data(),qr.data(),qrcodegen_Ecc_LOW,1,40,qrcodegen_Mask_AUTO,true))return;
    const int size=qrcodegen_getSize(qr.data());
    for(int y=-2;y<size+2;y+=2){for(int x=-2;x<size+2;++x){
        const bool top=!qrcodegen_getModule(qr.data(),x,y),bottom=!qrcodegen_getModule(qr.data(),x,y+1);
        std::cout<<(top?bottom?"\u2588":"\u2580":bottom?"\u2584":" ");}std::cout<<'\n';}
}
}
int main(int argc,char** argv) {
    int seconds=30,choice=-1;std::string root="state";
    for(int i=1;i<argc;++i) {
        const std::string a=argv[i];
        if(a=="--seconds"&&i+1<argc)seconds=std::atoi(argv[++i]);
        else if(a=="--game"&&i+1<argc)choice=std::atoi(argv[++i]);
        else if(a=="--state"&&i+1<argc)root=argv[++i];
        else {std::cout<<"usage: opennow-cli [--game N] [--seconds N] [--state DIR]\nRun from the repository root. Lists your library, or streams game N for a while to DIR/video.h264.\n";return a=="--help"?0:2;}
    }
    std::filesystem::create_directories(root);
#ifndef _WIN32
    ::chmod(root.c_str(),0700);
#endif
    opennow_set_paths(root.c_str(),"core/assets");opennow_open_log("opennow.log",1);
    std::signal(SIGINT,[](int){interrupted=1;});
    FileVideo video(root+"/video.h264");FileAudio audio(root+"/audio.pcm");
    StreamSettings settings=settingsFor(StreamProfile::native_1080);settings.bitrate_kbps=30000;
    App app(video,audio,settings);app.start();
    std::string code,message;bool asked=false,launched=false;int result=0;
    auto streamEnd=std::chrono::steady_clock::time_point::max();
    while(!interrupted) {
        const auto s=app.snapshot();
        if(s.message!=message){message=s.message;if(s.screen!=Screen::streaming)std::cout<<message<<std::endl;}
        if(s.screen==Screen::signIn) {
            if(!asked){asked=true;app.signIn();}
            else if(!s.code.empty()&&s.code!=code){code=s.code;printQr(s.qrUrl);std::cout<<"Or open "<<s.url<<" and enter "<<code<<std::endl;}
            else if(s.code.empty()&&!code.empty()){result=1;break;}
        } else if(s.screen==Screen::error){std::cout<<"FAILED: "<<s.message<<std::endl;result=1;break;}
        else if(s.screen==Screen::library&&!launched) {
            for(std::size_t i=0;i<s.games.size();++i)std::cout<<i<<"  "<<s.games[i].title<<"  ["<<s.games[i].store<<"]\n";
            if(choice<0)break;
            if(static_cast<std::size_t>(choice)>=s.games.size()){std::cout<<"No game "<<choice<<"\n";result=2;break;}
            launched=true;app.launch(static_cast<unsigned>(choice));
        } else if(s.screen==Screen::streaming) {
            const auto now=std::chrono::steady_clock::now();
            if(streamEnd==std::chrono::steady_clock::time_point::max()){streamEnd=now+std::chrono::seconds(seconds);std::cout<<"Streaming"<<std::endl;}
            GamepadState pad;pad.connected=true;app.input(pad);
            app.media().presented=app.media().frames.load();
            if(now>=streamEnd)break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    app.shutdown();return result;
}
