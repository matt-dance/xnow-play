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
constexpr int heights[]={720,1080,1440,2160},rates[]={30,60,120};
constexpr int minMbps=5,maxMbps=100,stepMbps=5;
template<std::size_t N> bool listed(const int (&values)[N],int v){return std::find(std::begin(values),std::end(values),v)!=std::end(values);}
int suggestedMbps(int height,int fps) {
    if(height==2160)return fps>60?100:75;
    const int base=height>=1440?45:height>=1080?30:15;return fps>60?base*5/3/stepMbps*stepMbps:base;
}
bool pictureAllowed(int height,int fps,const Limits& limits) {
    // A stream and its HDMI output can run at different rates. Only presets depend on HDMI.
    return subscriptionAllows(limits.plan,widthFor(height),height,fps);
}
// Largest allowed picture at or below the wanted one: resolution is kept over frame rate.
void fit(Preferences& p,const Limits& limits) {
    for(auto h=std::rbegin(heights);h!=std::rend(heights);++h)for(auto f=std::rbegin(rates);f!=std::rend(rates);++f)
        if(*h<=p.height&&*f<=p.fps&&pictureAllowed(*h,*f,limits)){p.height=*h;p.fps=*f;return;}
    p.height=720;p.fps=30;
}
const char* codecName(CodecChoice c){return c==CodecChoice::h264?"H.264":c==CodecChoice::hevc?"HEVC (H.265)":"Automatic";}
const char* hdrName(HdrChoice h){return h==HdrChoice::on?"On":h==HdrChoice::off?"Off":"Automatic";}
}
int widthFor(int height) noexcept {return height*16/9;}
bool usesHdr(const Preferences& p,const Device& d) noexcept {
    if(p.codec==CodecChoice::h264)return false;
    return p.hdr==HdrChoice::on||(p.hdr==HdrChoice::automatic&&d.displayHdr);
}
bool usesHevc(const Preferences& p,const Device& d) noexcept {
    return p.codec==CodecChoice::hevc||usesHdr(p,d)||(p.codec==CodecChoice::automatic&&(p.height>1080||p.fps>60));
}
const char* unavailable(const Preferences& p,const Limits& limits) noexcept {
    if(!listed(heights,p.height)||!listed(rates,p.fps)||p.mbps<minMbps||p.mbps>maxMbps)return "Unsupported value";
    // Microsoft documents H.264 decoding on Xbox up to 1080p60, HEVC well past 1440p120's pixel rate.
    if(p.codec==CodecChoice::h264&&(p.height>1080||p.fps>60))return "H.264 on Xbox is limited to 1080p at 60 FPS";
    if(p.codec==CodecChoice::h264&&p.hdr==HdrChoice::on)return "HDR requires HEVC (H.265)";
    if(p.engine==EngineChoice::webrtc&&p.height>1440)return "WebRTC is limited to 1440p";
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
    if(p.codec==CodecChoice::h264&&(p.height>1080||p.fps>60||p.hdr==HdrChoice::on))p.codec=CodecChoice::automatic;
    if(p.height>1440)p.engine=EngineChoice::automatic;
    if((p.sync==SyncMode::vsync120&&!limits.device.display120)||(p.sync==SyncMode::vrr&&!limits.device.vrr))p.sync=SyncMode::vsync;
}
Preferences presetFor(Preset preset,const Limits& limits,const Preferences& keep) {
    Preferences p=keep;p.codec=CodecChoice::automatic;p.engine=EngineChoice::automatic;
    switch(preset) {
    case Preset::compatible:p.height=1080;p.fps=60;break;
    // Series S aims games at 1440p with less GPU to spare, so it trades frame rate for sharpness first.
    case Preset::balanced:p.height=limits.device.console==Console::seriesX?1440:1080;p.fps=limits.device.console==Console::seriesX?60:120;break;
    case Preset::best:
        p.height=limits.device.console==Console::seriesX&&limits.device.display4k&&pictureAllowed(2160,60,limits)?2160:1440;
        p.fps=limits.device.console==Console::seriesS||(p.height==2160&&!limits.device.display4k120)?60:120;
        break;
    case Preset::custom:return keep;
    }
    if(!limits.device.display120)p.fps=std::min(p.fps,60);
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
        if(p.height>1440)p.engine=EngineChoice::automatic;
        freeCodec();p.mbps=suggestedMbps(p.height,p.fps);break;
    }
    case Setting::frameRate: {
        const int fps=next(rates,p.fps,[&](int f){return pictureAllowed(720,f,limits);});
        if(fps==p.fps)break;
        p.fps=fps;
        for(auto h=std::rbegin(heights);h!=std::rend(heights);++h)
            if(*h<=p.height&&pictureAllowed(*h,fps,limits)){p.height=*h;break;}
        freeCodec();p.mbps=suggestedMbps(p.height,p.fps);break;
    }
    case Setting::bitrate:p.mbps=std::clamp(p.mbps+step*stepMbps,minMbps,maxMbps);break;
    case Setting::codec: {
        const int at=(static_cast<int>(p.codec)+step+3)%3;p.codec=static_cast<CodecChoice>(at);
        if(p.codec==CodecChoice::h264){p.height=std::min(p.height,1080);p.fps=std::min(p.fps,60);if(p.hdr==HdrChoice::on)p.hdr=HdrChoice::off;fit(p,limits);}
        break;
    }
    case Setting::hdr: {
        const int at=(static_cast<int>(p.hdr)+step+3)%3;p.hdr=static_cast<HdrChoice>(at);
        if(p.hdr==HdrChoice::on&&p.codec==CodecChoice::h264)p.codec=CodecChoice::automatic;
        break;
    }
    case Setting::engine:
        p.engine=p.engine==EngineChoice::automatic?EngineChoice::webrtc:EngineChoice::automatic;
        if(p.engine==EngineChoice::webrtc&&p.height>1440){p.height=1440;fit(p,limits);p.mbps=suggestedMbps(p.height,p.fps);}
        break;
    case Setting::region: {
        int at=-1;for(std::size_t i=0;i<regions.size();++i)if(regions[i].name==p.region)at=static_cast<int>(i);
        const int n=static_cast<int>(regions.size())+1;at=(at+1+step+n)%n; // slot 0 is automatic
        p.region=at?regions[static_cast<std::size_t>(at-1)].name:"";break;
    }
    case Setting::deadzone:p.deadzone=std::clamp(p.deadzone+step*2,0,30);break;
    case Setting::vibration:p.vibration=!p.vibration;break;
    case Setting::remoteInput:p.remoteInput=!p.remoteInput;break;
    case Setting::stats:p.stats=!p.stats;break;
    case Setting::sounds:p.sounds=!p.sounds;break;
    case Setting::sync: {
        const auto offered=[&](SyncMode m){return m==SyncMode::vsync120?limits.device.display120:m!=SyncMode::vrr||limits.device.vrr;};
        int at=static_cast<int>(p.sync);do at=(at+step+3)%3;while(!offered(static_cast<SyncMode>(at)));
        p.sync=static_cast<SyncMode>(at);break;
    }
    case Setting::count:break;
    }
}
// NVIDIA ends native sessions at 1080p120 before the first picture, so do not spend a game start on trying.
static bool nativeWorks(const Preferences& p) noexcept {return p.height>=1440||p.fps<120;}
StreamSettings streamSettings(const Preferences& p,const Device& d) noexcept {
    StreamSettings s;s.width=widthFor(p.height);s.height=p.height;s.fps=p.fps;s.bitrate_kbps=p.mbps*1000;
    const bool hdr=usesHdr(p,d);
    s.mode=hdr?VideoMode::hevcMain10HdrHardware:usesHevc(p,d)?VideoMode::hevcMain10SdrHardware:VideoMode::h264Hardware;
    s.engine=p.height>1440?StreamEngine::classic:p.engine==EngineChoice::webrtc||!nativeWorks(p)?StreamEngine::webrtc:StreamEngine::automatic;
    s.quality=QualityMode::original;s.network=NetworkPolicy::fixed;return s;
}
const char* consoleName(Console c) noexcept {return c==Console::seriesS?"Xbox Series S":c==Console::seriesX?"Xbox Series X":"This device";}
const char* syncModeName(SyncMode m) noexcept {return m==SyncMode::vsync120?"VSync at 120 Hz":m==SyncMode::vrr?"VRR (fastest)":"VSync";}
std::string planName(const Subscription& plan) {
    std::string name=plan.loaded?plan.tier:"";
    for(std::size_t i=1;i<name.size();++i)if(name[i]>='A'&&name[i]<='Z'&&name[i-1]!=' ')name[i]+=32;
    return name;
}
std::vector<SettingRow> settingRows(const Preferences& p,const Limits& limits,const std::vector<Region>& regions) {
    const char* presets[]={"Most compatible","Balanced","Best","Custom"};
    std::string region="Automatic";
    if(!p.region.empty()) {
        region=p.region+" (not offered now)";
        for(const auto& r:regions)if(r.name==p.region)region=r.name+(r.latencyMs?" ("+std::to_string(r.latencyMs)+" ms)":"");
    }
    const std::string codec=p.codec==CodecChoice::automatic?std::string("Automatic (")+(usesHevc(p,limits.device)?"HEVC)":"H.264)"):codecName(p.codec);
    const std::string hdr=p.hdr==HdrChoice::automatic?std::string("Automatic (")+(usesHdr(p,limits.device)?"On)":"Off)"):hdrName(p.hdr);
    return {{"Preset",presets[static_cast<int>(currentPreset(p,limits))]},{"Resolution",std::to_string(widthFor(p.height))+" x "+std::to_string(p.height)},
        {"Frame rate",std::to_string(p.fps)+" FPS"},{"Maximum bitrate",std::to_string(p.mbps)+" Mb/s"},{"Video codec",codec},
        {"HDR",hdr},{"Connection",p.engine==EngineChoice::webrtc?"WebRTC only":"Automatic"},{"Data center",region},
        {"Display sync",syncModeName(p.sync)},{"Stream statistics",p.stats?"Shown":"Hidden"},
        {"Menu sounds",p.sounds?"On":"Off"},
        {"Stick dead zone",std::to_string(p.deadzone)+"%"},{"Vibration",p.vibration?"On":"Off"},
        {"Network KBM",p.remoteInput?"On":"Off"}};
}
std::string settingHelp(Setting setting,const Preferences& p,const Limits& limits) {
    switch(setting) {
    case Setting::preset:return std::string("Starting points for ")+consoleName(limits.device.console)+". Changing anything below makes it Custom.";
    case Setting::resolution:return "4K uses HEVC and has no WebRTC fallback. Your Xbox scales the picture to its HDMI output.";
    case Setting::frameRate:
        if(!subscriptionAllows(limits.plan,1280,720,120))return "Your plan does not include 120 FPS.";
        if(!limits.device.display120)return "You can request 120 FPS, but Xbox has not reported a 120 Hz mode. A 60 Hz output can show at most 60 frames per second.";
        if(p.height==2160&&!limits.device.display4k120)return "Xbox has not reported 4K at 120 Hz. You can still request 120 FPS. HDMI output may stay at 60 Hz.";
        return "120 FPS asks Xbox for a 120 Hz output. The actual frame rate depends on the game and connection.";
    case Setting::bitrate: {
        const int tenths=(p.mbps*45+5)/10; // 1 Mb/s is 0.45 GB per hour
        return "The most the stream may use: up to "+std::to_string(tenths/10)+"."+std::to_string(tenths%10)+" GB per hour. Lower it if the picture breaks up.";
    }
    case Setting::codec:return "H.264 stops at 1080p60 without HDR on Xbox. HEVC goes higher, supports HDR10 and looks better at the same bitrate.";
    case Setting::hdr:
        if(p.hdr==HdrChoice::off)return "Always streams in standard dynamic range (SDR).";
        if(p.hdr==HdrChoice::on) {
            if(!limits.device.displayHdr)return "Always requests HDR10 over HEVC, even though Xbox has not reported an HDR10 TV mode. Games without HDR stay in SDR.";
            return "Always requests HDR10 over HEVC. Your TV switches to HDR10 once a game outputs an HDR picture.";
        }
        if(p.codec==CodecChoice::h264)return "HDR10 requires HEVC (H.265). Switch Video codec off H.264 to use HDR.";
        if(limits.device.displayHdr)return "Requests HDR10 automatically because Xbox reported an HDR10 mode for this TV. Games without HDR stay in SDR.";
        return "Turns on HDR10 automatically on HDR10 TVs. Xbox has not reported HDR10 for this display, so streams stay in SDR.";
    case Setting::engine:
        if(p.engine==EngineChoice::webrtc)return "Always uses WebRTC, up to 1440p. Choose it if games start slowly or the picture is not right with Automatic.";
        if(p.height>1440)return "4K works only over NVIDIA's native connection (NVST). Below 4K, WebRTC takes over if that cannot start.";
        if(!nativeWorks(p))return "Uses WebRTC here, because NVIDIA's native connection (NVST) does not work at 120 FPS below 1440p.";
        return "Tries NVIDIA's native connection (NVST) first. If it cannot start, the game starts over WebRTC instead.";
    case Setting::region:return "Nearer is usually better. X measures the delay to each data center.";
    case Setting::deadzone:return "Raise it if the camera drifts. Lower it for finer aim.";
    case Setting::vibration:return "Let games rumble your controller.";
    case Setting::remoteInput:return "Use a keyboard and mouse from a nearby computer over encrypted local UDP. Turn on, run xnow-kbm on your computer, and enter the 4-digit PIN.";
    case Setting::stats:return "Show frame rate, delay and bitrate along the top while you play. Leave it hidden for the lowest delay.";
    case Setting::sounds:return "Play soft tactile sounds when moving through menus, switching tabs and launching games.";
    case Setting::sync:
        if(p.sync==SyncMode::vsync120)return "No tearing. The TV refreshes twice as often, so even 60 FPS games respond sooner.";
        if(p.sync==SyncMode::vrr)return "Least delay: each frame is shown the moment it is ready. Turn on VRR in your Xbox settings too, or the picture may tear.";
        if(!limits.device.display120)return "No tearing. VSync at 120 Hz responds sooner, but your Xbox does not report a 120 Hz mode for this TV.";
        return "No tearing. VSync at 120 Hz also avoids tearing and responds sooner on this TV.";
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
        else if(key=="hdr"&&n>=0&&n<=2)p.hdr=static_cast<HdrChoice>(n);
        else if(key=="engine"&&n>=0&&n<=1)p.engine=static_cast<EngineChoice>(n);
        else if(key=="deadzone")p.deadzone=n;else if(key=="vibration")p.vibration=n!=0;else if(key=="stats")p.stats=n!=0;else if(key=="sounds")p.sounds=n!=0;
        else if(key=="remote_input")p.remoteInput=n!=0;
        else if(key=="sync"&&n>=0&&n<=2)p.sync=static_cast<SyncMode>(n);
        else if(key=="tearing"&&n!=0)p.sync=SyncMode::vrr;
    }
    constrain(p,limits);return p;
}
bool savePreferences(const char* path,const Preferences& p) noexcept try {
    const std::string temporary=std::string(path)+".tmp";
    {
        std::ofstream file(temporary,std::ios::trunc);
        file<<"height="<<p.height<<"\nfps="<<p.fps<<"\nmbps="<<p.mbps<<"\ncodec="<<static_cast<int>(p.codec)<<"\nhdr="<<static_cast<int>(p.hdr)<<"\nengine="<<static_cast<int>(p.engine)<<"\nregion="<<p.region
            <<"\ndeadzone="<<p.deadzone<<"\nvibration="<<p.vibration<<"\nstats="<<p.stats<<"\nsounds="<<p.sounds<<"\nremote_input="<<p.remoteInput<<"\nsync="<<static_cast<int>(p.sync)<<"\n";
        file.close();if(!file)return false;
    }
    std::error_code error;std::filesystem::rename(temporary,path,error);return !error;
} catch(...) {return false;}
}
