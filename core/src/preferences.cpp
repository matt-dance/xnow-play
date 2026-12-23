// SPDX-License-Identifier: GPL-3.0-or-later
#include "preferences.hpp"
#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
namespace opennow {
namespace {
constexpr int heights[]={720,1080,1440},rates[]={30,60,120};
constexpr int minMbps=5,maxMbps=100,stepMbps=5;
template<std::size_t N> bool listed(const int (&values)[N],int v){return std::find(std::begin(values),std::end(values),v)!=std::end(values);}
int suggestedMbps(int height,int fps) {
    const int base=height>=1440?45:height>=1080?30:15;return fps>60?base*5/3/stepMbps*stepMbps:base;
}
bool pictureAllowed(int height,int fps,const Limits& limits) {
    return (fps<=60||limits.device.display120)&&subscriptionAllows(limits.plan,widthFor(height),height,fps);
}
// Largest allowed picture at or below the wanted one: resolution is kept over frame rate.
void fit(Preferences& p,const Limits& limits) {
    for(auto h=std::rbegin(heights);h!=std::rend(heights);++h)for(auto f=std::rbegin(rates);f!=std::rend(rates);++f)
        if(*h<=p.height&&*f<=p.fps&&pictureAllowed(*h,*f,limits)){p.height=*h;p.fps=*f;return;}
    p.height=720;p.fps=30;
}
const char* codecName(CodecChoice c){return c==CodecChoice::h264?"H.264":c==CodecChoice::hevc?"HEVC (H.265)":"Automatic";}
}
int widthFor(int height) noexcept {return height*16/9;}
bool usesHevc(const Preferences& p) noexcept {
    return p.codec==CodecChoice::hevc||(p.codec==CodecChoice::automatic&&(p.height>1080||p.fps>60));
}
const char* unavailable(const Preferences& p,const Limits& limits) noexcept {
    if(!listed(heights,p.height)||!listed(rates,p.fps)||p.mbps<minMbps||p.mbps>maxMbps)return "Unsupported value";
    // Microsoft documents H.264 decoding on Xbox up to 1080p60, HEVC well past 1440p120's pixel rate.
    if(p.codec==CodecChoice::h264&&(p.height>1080||p.fps>60))return "H.264 on Xbox is limited to 1080p at 60 FPS";
    if(p.fps>60&&!limits.device.display120)return "This display has no 120 Hz mode";
    if(!subscriptionAllows(limits.plan,widthFor(p.height),p.height,p.fps))return "Your GeForce NOW plan does not include this";
    return nullptr;
}
void constrain(Preferences& p,const Limits& limits) {
    const Preferences defaults;
    if(!listed(heights,p.height))p.height=defaults.height;
    if(!listed(rates,p.fps))p.fps=defaults.fps;
    p.mbps=std::clamp(p.mbps/stepMbps*stepMbps,minMbps,maxMbps);p.deadzone=std::clamp(p.deadzone,0,30);
    if(!validRegionName(p.region.c_str()))p.region.clear();
    fit(p,limits);
    if(p.codec==CodecChoice::h264&&(p.height>1080||p.fps>60))p.codec=CodecChoice::automatic;
    if(p.sync==SyncMode::vsync120&&!limits.device.display120)p.sync=SyncMode::vsync;
}
Preferences presetFor(Preset preset,const Limits& limits,const Preferences& keep) {
    Preferences p=keep;p.codec=CodecChoice::automatic;
    switch(preset) {
    case Preset::compatible:p.height=1080;p.fps=60;break;
    // Series S aims games at 1440p with less GPU to spare, so it trades frame rate for sharpness first.
    case Preset::balanced:p.height=limits.device.console==Console::seriesX?1440:1080;p.fps=limits.device.console==Console::seriesX?60:120;break;
    case Preset::best:p.height=1440;p.fps=limits.device.console==Console::seriesS?60:120;break;
    case Preset::custom:return keep;
    }
    fit(p,limits);p.mbps=suggestedMbps(p.height,p.fps);return p;
}
Preset currentPreset(const Preferences& p,const Limits& limits) {
    for(const auto preset:{Preset::compatible,Preset::balanced,Preset::best})if(presetFor(preset,limits,p)==p)return preset;
    return Preset::custom;
}
void change(Preferences& p,Setting setting,int direction,const Limits& limits,const std::vector<Region>& regions) {
    const int step=direction<0?-1:1;
    const auto next=[step](const auto& values,int current,auto allowed) {
        const int n=static_cast<int>(std::size(values));
        int at=static_cast<int>(std::find(std::begin(values),std::end(values),current)-std::begin(values));
        for(at+=step;at>=0&&at<n;at+=step)if(allowed(values[at]))return values[at];
        return current;
    };
    const auto freeCodec=[&]{if(p.codec==CodecChoice::h264&&(p.height>1080||p.fps>60))p.codec=CodecChoice::automatic;};
    switch(setting) {
    case Setting::preset: {
        // Presets can coincide when the display or plan narrows them, so step to the next different picture.
        int at=static_cast<int>(currentPreset(p,limits));
        if(at==static_cast<int>(Preset::custom))at=step>0?-1:3;
        for(at+=step;at>=0&&at<3;at+=step) {
            const auto q=presetFor(static_cast<Preset>(at),limits,p);if(!(q==p)){p=q;break;}
        }
        break;
    }
    case Setting::resolution: {
        const int height=next(heights,p.height,[&](int h){return pictureAllowed(h,30,limits);});
        if(height==p.height)break;
        p.height=height;while(!pictureAllowed(p.height,p.fps,limits)&&p.fps>30)p.fps=p.fps>60?60:30;
        freeCodec();p.mbps=suggestedMbps(p.height,p.fps);break;
    }
    case Setting::frameRate: {
        const int fps=next(rates,p.fps,[&](int f){return pictureAllowed(p.height,f,limits)||pictureAllowed(720,f,limits);});
        if(fps==p.fps)break;
        p.fps=fps;while(!pictureAllowed(p.height,p.fps,limits)&&p.height>720)p.height=p.height>1080?1080:720;
        freeCodec();p.mbps=suggestedMbps(p.height,p.fps);break;
    }
    case Setting::bitrate:p.mbps=std::clamp(p.mbps+step*stepMbps,minMbps,maxMbps);break;
    case Setting::codec: {
        const int at=(static_cast<int>(p.codec)+step+3)%3;p.codec=static_cast<CodecChoice>(at);
        if(p.codec==CodecChoice::h264){p.height=std::min(p.height,1080);p.fps=std::min(p.fps,60);fit(p,limits);}
        break;
    }
    case Setting::region: {
        int at=-1;for(std::size_t i=0;i<regions.size();++i)if(regions[i].name==p.region)at=static_cast<int>(i);
        const int n=static_cast<int>(regions.size())+1;at=(at+1+step+n)%n; // slot 0 is automatic
        p.region=at?regions[static_cast<std::size_t>(at-1)].name:"";break;
    }
    case Setting::deadzone:p.deadzone=std::clamp(p.deadzone+step*2,0,30);break;
    case Setting::vibration:p.vibration=!p.vibration;break;
    case Setting::stats:p.stats=!p.stats;break;
    case Setting::lowLatencySync: {
        const SyncMode modes120[]={SyncMode::vsync,SyncMode::vsync120,SyncMode::vrr};
        const SyncMode modes60[]={SyncMode::vsync,SyncMode::vrr};
        const SyncMode* list=limits.device.display120?modes120:modes60;
        const int n=limits.device.display120?3:2;
        int at=0;for(int i=0;i<n;++i)if(list[i]==p.sync){at=i;break;}
        p.sync=list[(at+step+n)%n];
        break;
    }
    case Setting::count:break;
    }
}
StreamSettings streamSettings(const Preferences& p) noexcept {
    StreamSettings s;s.width=widthFor(p.height);s.height=p.height;s.fps=p.fps;s.bitrate_kbps=p.mbps*1000;
    s.mode=usesHevc(p)?VideoMode::hevcMain10SdrHardware:VideoMode::h264Hardware;
    s.quality=QualityMode::original;s.network=NetworkPolicy::fixed;return s;
}
const char* consoleName(Console c) noexcept {return c==Console::seriesS?"Xbox Series S":c==Console::seriesX?"Xbox Series X":"This device";}
const char* syncModeName(SyncMode m) noexcept {
    switch(m) {
    case SyncMode::vsync:return "VSync (Tear-Free)";
    case SyncMode::vsync120:return "120 Hz VSync (Tear-Free)";
    case SyncMode::vrr:return "VRR / Uncapped (Fastest)";
    }
    return "VSync (Tear-Free)";
}
std::vector<SettingRow> settingRows(const Preferences& p,const Limits& limits,const std::vector<Region>& regions) {
    const char* presets[]={"Most compatible","Balanced","Best","Custom"};
    std::string region="Automatic";
    if(!p.region.empty()) {
        region=p.region+"  (not offered now)";
        for(const auto& r:regions)if(r.name==p.region)region=r.name+(r.latencyMs?"  "+std::to_string(r.latencyMs)+" ms":"");
    }
    const std::string codec=p.codec==CodecChoice::automatic?std::string("Automatic (")+(usesHevc(p)?"HEVC)":"H.264)"):codecName(p.codec);
    return {{"Preset",presets[static_cast<int>(currentPreset(p,limits))]},{"Resolution",std::to_string(widthFor(p.height))+" x "+std::to_string(p.height)},
        {"Frame rate",std::to_string(p.fps)+" FPS"},{"Maximum bitrate",std::to_string(p.mbps)+" Mb/s"},{"Video codec",codec},{"Data center",region},
        {"Stick dead zone",std::to_string(p.deadzone)+"%"},{"Vibration",p.vibration?"On":"Off"},{"Stream statistics",p.stats?"Shown":"Hidden"},
        {"Display sync",syncModeName(p.sync)}};
}
std::string settingHelp(Setting setting,const Preferences& p,const Limits& limits) {
    switch(setting) {
    case Setting::preset:return std::string("Starting points for ")+consoleName(limits.device.console)+". Changing anything below makes it Custom.";
    case Setting::resolution:return "Up to 1440p on this kind of connection. The console scales the picture to your TV.";
    case Setting::frameRate:
        if(!limits.device.display120)return "120 FPS needs a 120 Hz mode, which the console does not report for this display.";
        if(!subscriptionAllows(limits.plan,1280,720,120))return "Your plan does not include 120 FPS.";
        return "120 FPS switches the display to 120 Hz while you play, if it can.";
    case Setting::bitrate: {
        const int tenths=(p.mbps*45+5)/10; // 1 Mb/s is 0.45 GB per hour
        return "The most the stream may use: up to "+std::to_string(tenths/10)+"."+std::to_string(tenths%10)+" GB per hour. Lower it if the picture breaks up.";
    }
    case Setting::codec:return "H.264 stops at 1080p60 on Xbox. HEVC goes higher and looks better at the same bitrate.";
    case Setting::region:return "Nearer is usually better. X measures the delay to each data center.";
    case Setting::deadzone:return "Raise it if the camera drifts. Lower it for finer aim.";
    case Setting::vibration:return "Pass cloud controller rumble motors through to your Xbox controller.";
    case Setting::stats:return "Show the live FPS, bitrate, network RTT, and decode latency overlay while playing.";
    case Setting::lowLatencySync:
        if(p.sync==SyncMode::vsync120)return "Keeps a 120 Hz TV at 120 Hz even on 60 FPS streams to halve VSync wait with zero tearing.";
        if(p.sync==SyncMode::vrr)return "Presents immediately as each decoded frame arrives. Tear-free on VRR/FreeSync TVs; may tear on fixed-refresh TVs.";
        if(!limits.device.display120)return "Standard tear-free VSync with 1-frame low-latency queue. 120 Hz VSync is unavailable because this display does not report 120 Hz.";
        return "Standard tear-free VSync with 1-frame low-latency queue. Switch to 120 Hz VSync to halve VSync wait without tearing.";
    default:return "";
    }
}
Preferences loadPreferences(const char* path,const Limits& limits) {
    Preferences p;std::ifstream file(path);std::string line;
    while(std::getline(file,line)&&line.size()<512) {
        const auto split=line.find('=');if(split==std::string::npos)continue;
        const auto key=line.substr(0,split),value=line.substr(split+1);int n=0;
        const bool number=std::from_chars(value.data(),value.data()+value.size(),n).ec==std::errc{};
        if(key=="region")p.region=value;
        else if(!number)continue;
        else if(key=="height")p.height=n;else if(key=="fps")p.fps=n;else if(key=="mbps")p.mbps=n;
        else if(key=="codec"&&n>=0&&n<=2)p.codec=static_cast<CodecChoice>(n);
        else if(key=="deadzone")p.deadzone=n;else if(key=="vibration")p.vibration=n!=0;else if(key=="stats")p.stats=n!=0;
        else if(key=="sync"&&n>=0&&n<=2)p.sync=static_cast<SyncMode>(n);
        else if(key=="tearing"&&n!=0)p.sync=SyncMode::vrr;
    }
    constrain(p,limits);return p;
}
bool savePreferences(const char* path,const Preferences& p) noexcept try {
    const std::string temporary=std::string(path)+".tmp";
    {
        std::ofstream file(temporary,std::ios::trunc);
        file<<"height="<<p.height<<"\nfps="<<p.fps<<"\nmbps="<<p.mbps<<"\ncodec="<<static_cast<int>(p.codec)<<"\nregion="<<p.region
            <<"\ndeadzone="<<p.deadzone<<"\nvibration="<<p.vibration<<"\nstats="<<p.stats<<"\nsync="<<static_cast<int>(p.sync)<<"\n";
        file.close();if(!file)return false;
    }
    std::error_code error;std::filesystem::rename(temporary,path,error);return !error;
} catch(...) {return false;}
}
