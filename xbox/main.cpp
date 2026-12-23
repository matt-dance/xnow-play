// SPDX-License-Identifier: GPL-3.0-or-later
#include <unknwn.h> // before C++/WinRT, so its types interoperate with classic COM
#include "app.hpp"
#include "audio_output.hpp"
#include "console.hpp"
#include "library_grid.hpp"
#include "platform.h"
#include "renderer.hpp"
#include "video_decoder.hpp"
#include <cstdio>
#include <thread>
#include <winrt/Windows.ApplicationModel.Activation.h>
#include <winrt/Windows.ApplicationModel.Core.h>
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Gaming.Input.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.UI.ViewManagement.h>
using namespace winrt;
using namespace Windows::ApplicationModel;
using namespace Windows::ApplicationModel::Core;
using namespace Windows::Gaming::Input;
using namespace Windows::UI::Core;
namespace {
opennow::GamepadState convert(const GamepadReading& r,int deadzone) {
    using B=GamepadButtons;opennow::GamepadState s;s.connected=true;
    constexpr std::pair<B,std::uint16_t> map[]={{B::DPadUp,opennow::padUp},{B::DPadDown,opennow::padDown},{B::DPadLeft,opennow::padLeft},
        {B::DPadRight,opennow::padRight},{B::Menu,opennow::padMenu},{B::View,opennow::padView},{B::LeftThumbstick,opennow::padL3},
        {B::RightThumbstick,opennow::padR3},{B::LeftShoulder,opennow::padLB},{B::RightShoulder,opennow::padRB},
        {B::A,opennow::padA},{B::B,opennow::padB},{B::X,opennow::padX},{B::Y,opennow::padY}};
    for(const auto& [button,bit]:map)if((r.Buttons&button)==button)s.buttons|=bit;
    s.triggers=static_cast<std::uint16_t>(opennow::trigger(r.LeftTrigger)|(opennow::trigger(r.RightTrigger)<<8));
    std::tie(s.lx,s.ly)=opennow::stick(r.LeftThumbstickX,r.LeftThumbstickY,deadzone);
    std::tie(s.rx,s.ry)=opennow::stick(r.RightThumbstickX,r.RightThumbstickY,deadzone);
    return s;
}
struct View:implements<View,IFrameworkViewSource,IFrameworkView> {
    IFrameworkView CreateView() {return *this;}
    void Initialize(const CoreApplicationView& view) {
        view.Activated([](auto&&,auto&&){CoreWindow::GetForCurrentThread().Activate();});
        CoreApplication::Suspending({this,&View::suspending});
        CoreApplication::Resuming([this](auto&&,auto&&){resumed_=true;});
        renderer_=std::make_unique<Renderer>();
        decoder_=std::make_unique<VideoDecoder>(renderer_->device());
    }
    void SetWindow(const CoreWindow& window) {
        window.Closed([this](auto&&,auto&&){closed_=true;});
        window.PointerCursor(nullptr);
        const auto size=displaySize();
        renderer_->attach(reinterpret_cast<::IUnknown*>(get_abi(window)),size.width,size.height);
        device_=detectDevice(); // needs the view
        startApp();
    }
    void Load(const hstring&) {}
    void Uninitialize() {}
    void Run() {
        // Otherwise the console treats B as "leave the app".
        SystemNavigationManager::GetForCurrentView().BackRequested([](auto&&,const BackRequestedEventArgs& e){e.Handled(true);});
        Windows::UI::ViewManagement::ApplicationView::GetForCurrentView().SetDesiredBoundsMode(
            Windows::UI::ViewManagement::ApplicationViewBoundsMode::UseCoreWindow); // draw to the screen edges
        const auto dispatcher=CoreWindow::GetForCurrentThread().Dispatcher();
        while(!closed_) {
            dispatcher.ProcessEvents(CoreProcessEventsOption::ProcessAllIfPresent);
            if(resumed_.exchange(false)&&!app_)startApp();
            const auto now=opennow_clock_us();
            opennow::Snapshot view;view.message="Paused";
            if(app_) {view=app_->snapshot();control(view,now);}
            if(renderer_->draw(view,selected_,settings_,*decoder_)&&app_)++app_->media().presented;
        }
        if(ending_.joinable())ending_.join();
        app_.reset();
    }
private:
    void startApp() {
        if(ending_.joinable())ending_.join(); // the decoder and audio output belong to one App at a time
        app_=std::make_unique<opennow::App>(*decoder_,audio_,device_);app_->start();
    }
    void suspending(const IInspectable&,const SuspendingEventArgs& args) {
        opennow_media_note("APP suspending");
        const auto deferral=args.SuspendingOperation().GetDeferral();
        matchDisplay(0,0);
        renderer_->trim();
        // If this outlasts the time the console allows, the saved record ends the session next start.
        if(ending_.joinable())ending_.join();
        ending_=std::thread([app=std::move(app_),deferral]() mutable {app.reset();deferral.Complete();});
    }
    void control(const opennow::Snapshot& view,std::uint64_t now) {
        using opennow::Screen;
        opennow::GamepadState pad;Gamepad device{nullptr};
        const auto pads=Gamepad::Gamepads();
        if(pads.Size()){device=pads.GetAt(0);pad=convert(device.GetCurrentReading(),view.preferences.deadzone);}
        const std::uint16_t pressed=pad.buttons&~previous_;previous_=pad.buttons;
        const bool streaming=view.screen==Screen::streaming;
        // 120 Hz only while a stream that fast is on screen; launching already knows what was accepted.
        matchDisplay(streaming?view.streamFps:0,view.streamHeight);
        app_->input(streaming?pad:opennow::GamepadState{});
        if(device) {
            if(const auto r=app_->takeRumble();r&&streaming&&view.preferences.vibration) {
                device.Vibration({r->lowFrequency/65535.0,r->highFrequency/65535.0,0,0});rumbleEnd_=now+r->durationMs*1000ull;
            } else if(rumbleEnd_&&(now>=rumbleEnd_||!streaming)) {device.Vibration({});rumbleEnd_=0;}
        }
        const std::uint16_t hold=streaming?opennow::padView|opennow::padMenu:view.screen==Screen::library&&!settings_.open?opennow::padView:0;
        if(!hold||(pad.buttons&hold)!=hold)holdSince_=0;
        else if(!holdSince_)holdSince_=now;
        else if(holdSince_!=UINT64_MAX&&now-holdSince_>1500000) {holdSince_=UINT64_MAX;if(streaming)app_->back();else app_->signOut();}
        if(streaming){settings_.open=false;return;}
        // Rising edges, plus the left stick with a repeat delay.
        int dx=((pressed&opennow::padRight)?1:0)-((pressed&opennow::padLeft)?1:0),dy=((pressed&opennow::padDown)?1:0)-((pressed&opennow::padUp)?1:0);
        const int sx=pad.lx>16000?1:pad.lx<-16000?-1:0,sy=pad.ly>16000?-1:pad.ly<-16000?1:0;
        if(!sx&&!sy)stickNext_=0;else if(now>=stickNext_){stickNext_=now+(stickNext_?150000:350000);dx+=sx;dy+=sy;}
        if(view.screen!=Screen::library)settings_.open=false;
        else if(settings_.open) {
            constexpr int rows=static_cast<int>(opennow::Setting::count);
            settings_.row=static_cast<unsigned>((static_cast<int>(settings_.row)+(dy>0)-(dy<0)+rows)%rows);
            if(dx) {
                auto preferences=view.preferences;
                opennow::change(preferences,static_cast<opennow::Setting>(settings_.row),dx,view.limits,view.regions);
                if(!(preferences==view.preferences))app_->setPreferences(preferences);
            }
            if((pressed&opennow::padX)&&!view.measuring)app_->measureRegions();
            if(pressed&(opennow::padB|opennow::padMenu))settings_.open=false;
            return;
        } else if(pressed&opennow::padMenu){settings_.open=true;return;}
        const auto count=static_cast<unsigned>(view.games.size());
        if(!view.signedIn||(view.screen==Screen::library&&selected_>=count))selected_=0;
        if(view.canSignOut&&(pressed&opennow::padB))app_->signOut();
        else if(view.screen==Screen::signIn&&(pressed&opennow::padA)&&view.code.empty())app_->signIn();
        if((view.screen==Screen::launching||view.screen==Screen::error)&&(pressed&opennow::padB))app_->back();
        if(view.screen==Screen::library) {
            selected_=libraryGrid::move(selected_,count,dx,dy);
            if(count&&(pressed&opennow::padA))app_->launch(selected_);
            else if(view.hasNext&&(pressed&opennow::padRB)){app_->page(1);selected_=0;}
            else if(view.page&&(pressed&opennow::padLB)){app_->page(-1);selected_=0;}
        }
    }
    std::unique_ptr<Renderer> renderer_;std::unique_ptr<VideoDecoder> decoder_;AudioOutput audio_;
    std::unique_ptr<opennow::App> app_;std::thread ending_;
    opennow::Device device_;SettingsPage settings_;
    std::atomic_bool resumed_{false};bool closed_=false;
    unsigned selected_=0;std::uint16_t previous_=0;std::uint64_t holdSince_=0,stickNext_=0,rumbleEnd_=0;
};
void failure(const char* text) {char note[512];std::snprintf(note,sizeof(note),"FATAL %s",text);opennow_media_note(note);}
}
int __stdcall wWinMain(HINSTANCE,HINSTANCE,PWSTR,int) {
    init_apartment();
    // LocalState is where Device Portal's file explorer finds the log.
    opennow_set_paths(to_string(Windows::Storage::ApplicationData::Current().LocalFolder().Path()).c_str(),
                      to_string(Package::Current().InstalledLocation().Path()).c_str());
    opennow_open_log("opennow.log",0);
    const auto version=Package::Current().Id().Version();char note[64];
    std::snprintf(note,sizeof(note),"APP start %u.%u.%u.%u",version.Major,version.Minor,version.Build,version.Revision);opennow_media_note(note);
    try {CoreApplication::Run(make<View>());}
    catch(const hresult_error& e){char text[256];std::snprintf(text,sizeof(text),"hr=0x%08x %s",static_cast<unsigned>(e.code().value),to_string(e.message()).c_str());failure(text);return 1;}
    catch(const std::exception& e){failure(e.what());return 1;}
    return 0;
}
