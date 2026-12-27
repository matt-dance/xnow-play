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
    explicit FileVideo(std::string root):root_(std::move(root)){}
    bool open(const StreamSettings& s) override {settings_=s;const auto path_=root_+(s.codec()==VideoCodec::hevc?"/video.hevc":"/video.h264");file_=std::fopen(path_.c_str(),"wb");return file_!=nullptr;}
    DecodeResult decode(const std::uint8_t* d,std::size_t n) override {
        return {std::fwrite(d,1,n,file_)==n,1,settings_.width,settings_.height,0};
    }
    void flush() override {}
    void close() override {if(file_)std::fclose(file_);file_=nullptr;}
private:
    std::string root_;std::FILE* file_=nullptr;StreamSettings settings_;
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
    int seconds=30;std::string game;std::string root="state";bool listRegions=false;std::vector<std::pair<std::string,std::string>> changes;
    for(int i=1;i<argc;++i) {
        const std::string a=argv[i];
        if(a=="--seconds"&&i+1<argc)seconds=std::atoi(argv[++i]);
        else if(a=="--game"&&i+1<argc)game=argv[++i];
        else if(a=="--state"&&i+1<argc)root=argv[++i];
        else if(a=="--regions")listRegions=true;
        else if((a=="--height"||a=="--fps"||a=="--mbps"||a=="--codec"||a=="--engine"||a=="--region"||a=="--console")&&i+1<argc)changes.emplace_back(a,argv[++i]);
        else {std::cout<<"usage: xnow-cli [--game NAME] [--seconds N] [--state DIR] [--regions]\n       [--height 720|1080|1440|2160] [--fps 30|60|120] [--mbps 5-100] [--codec auto|h264|hevc] [--engine auto|webrtc] [--region NAME|auto] [--console s|x]\nSettings are remembered. Run from the repository root. Lists your library, or streams the first game whose title contains NAME to DIR/video.h264 or .hevc.\n";return a=="--help"?0:2;}
    }
    std::filesystem::create_directories(root);
#ifndef _WIN32
    ::chmod(root.c_str(),0700);
#endif
    opennow_set_paths(root.c_str(),"core/assets");opennow_open_log("xnow.log",1);
    std::signal(SIGINT,[](int){interrupted=1;});
    FileVideo video(root);FileAudio audio(root+"/audio.pcm");
    Device console;for(const auto& [key,value]:changes)if(key=="--console")console.console=value=="s"?Console::seriesS:Console::seriesX;
    App app(video,audio,console);
    if(!changes.empty()) {
        auto p=app.snapshot().preferences;
        for(const auto& [key,value]:changes) {
            if(key=="--height")p.height=std::atoi(value.c_str());
            if(key=="--fps")p.fps=std::atoi(value.c_str());
            if(key=="--mbps")p.mbps=std::atoi(value.c_str());
            if(key=="--codec")p.codec=value=="h264"?CodecChoice::h264:value=="hevc"?CodecChoice::hevc:CodecChoice::automatic;
            if(key=="--engine")p.engine=value=="webrtc"?EngineChoice::webrtc:EngineChoice::automatic;
            if(key=="--region")p.region=value=="auto"?"":value;
        }
        if(const char* why=unavailable(p,app.snapshot().limits)){std::cout<<why<<"\n";return 2;}
        app.setPreferences(p);
    }
    app.start();
    std::string code,message;bool asked=false,launched=false,measured=false;int result=0,planWait=0;
    auto streamEnd=std::chrono::steady_clock::time_point::max();
    while(!interrupted) {
        const auto s=app.snapshot();
        if(s.message!=message){message=s.message;if(s.screen!=Screen::streaming)std::cout<<message<<std::endl;}
        if(s.screen==Screen::signIn) {
            if(!asked){asked=true;app.signIn();}
            else if(!s.code.empty()&&s.code!=code){code=s.code;printQr(s.qrUrl);std::cout<<"Or open "<<s.url<<" and enter "<<code<<std::endl;}
            else if(s.code.empty()&&!code.empty()){result=1;break;}
        } else if(s.screen==Screen::error){std::cout<<"FAILED: "<<s.message<<std::endl;result=1;break;}
        else if(s.catalogFailed){std::cout<<"FAILED: "<<s.message<<std::endl;result=1;break;}
        else if(s.screen==Screen::library&&!launched&&(!s.limits.plan.loaded&&planWait++<250)){} // up to 5 s for the plan
        else if(s.screen==Screen::library&&listRegions) {
            if(!measured){measured=true;std::cout<<"Measuring data centers..."<<std::endl;app.measureRegions();continue;}
            if(s.measuring)continue;
            for(const auto& r:s.regions)std::cout<<(r.latencyMs?std::to_string(r.latencyMs)+" ms":std::string("-"))<<"\t"<<r.name<<"\n";
            break;
        } else if(s.screen==Screen::library&&!launched) {
            std::cout<<"Plan: "<<(s.limits.plan.loaded?s.limits.plan.tier:"unknown")<<"\n";
            for(const auto& row:settingRows(s.preferences,s.limits,s.regions))std::cout<<"  "<<row.name<<": "<<row.value<<"\n";
            for(std::size_t i=0;i<s.games.size();++i) {
                std::cout<<i<<"  "<<s.games[i].title<<"  [";
                if(s.games[i].stores.empty())std::cout<<s.games[i].store;
                else for(std::size_t j=0;j<s.games[i].stores.size();++j)std::cout<<(j?", ":"")<<s.games[i].stores[j].store;
                std::cout<<"]\n";
            }
            if(game.empty())break;
            // By name: the list is ordered by last played, so numbers change after every game.
            const auto lower=[](std::string t){for(char& c:t)if(c>='A'&&c<='Z')c+=32;return t;};
            std::size_t choice=0;while(choice<s.games.size()&&lower(s.games[choice].title).find(lower(game))==std::string::npos)++choice;
            if(choice==s.games.size()){std::cout<<"No game matches "<<game<<"\n";result=2;break;}
            std::cout<<"Playing "<<s.games[choice].title<<" ["<<s.games[choice].store<<"]\n";
            launched=true;app.launch(static_cast<unsigned>(choice),s.games[choice]);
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
