// SPDX-License-Identifier: GPL-3.0-or-later
#include <unknwn.h> // before C++/WinRT, so its types interoperate with classic COM
#include "app.hpp"
#include "audio_output.hpp"
#include "console.hpp"
#include "library_grid.hpp"
#include "platform.h"
#include "renderer.hpp"
#include "video_decoder.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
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
opennow::GamepadState neutralConnected() noexcept {
    opennow::GamepadState s;s.connected=true;return s;
}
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
        inputWake_=CreateEventExW(nullptr,nullptr,0,EVENT_MODIFY_STATE|SYNCHRONIZE);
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
    void Uninitialize() {
        stopInputThread();
        if(inputWake_){CloseHandle(inputWake_);inputWake_=nullptr;}
    }
    void Run() {
        // Otherwise the console treats B as "leave the app".
        SystemNavigationManager::GetForCurrentView().BackRequested([](auto&&,const BackRequestedEventArgs& e){e.Handled(true);});
        Windows::UI::ViewManagement::ApplicationView::GetForCurrentView().SetDesiredBoundsMode(
            Windows::UI::ViewManagement::ApplicationViewBoundsMode::UseCoreWindow); // draw to the screen edges
        const auto dispatcher=CoreWindow::GetForCurrentThread().Dispatcher();
        while(!closed_) {
            if(streamingMode_)decoder_->waitForFrame(4); // wake tightly on newly decoded GPU frames
            dispatcher.ProcessEvents(CoreProcessEventsOption::ProcessAllIfPresent);
            if(resumed_.exchange(false)&&!app_)startApp();
            const auto now=opennow_clock_us();
            opennow::Snapshot view;view.message="Paused";
            if(app_) {view=app_->snapshot();control(view,now);}
            streamingMode_=view.screen==opennow::Screen::streaming;
            const bool useTearing=streamingMode_&&renderer_->tearingSupported()&&view.preferences.sync==opennow::SyncMode::vrr;
            const bool overlayChanged=ui_.quickOverlayOpen!=lastOverlayOpen_||ui_.quickRow!=lastQuickRow_||
                view.preferences.stats!=lastStatsOn_||view.inputReady!=lastInputReady_||
                view.preferences.sync!=lastSync_||(view.preferences.stats&&view.stats!=lastStatsText_);
            if(!useTearing||!vrrPresentedOnce_||decoder_->hasFrame()||overlayChanged) {
                const auto drawn=renderer_->draw(view,ui_,*decoder_);
                vrrPresentedOnce_=streamingMode_;
                lastOverlayOpen_=ui_.quickOverlayOpen;lastQuickRow_=ui_.quickRow;
                lastStatsOn_=view.preferences.stats;lastInputReady_=view.inputReady;
                lastSync_=view.preferences.sync;
                if(view.preferences.stats)lastStatsText_=view.stats;else lastStatsText_.clear();
                if(drawn.freshFrame&&app_) {
                    ++app_->media().presented;
                    if(drawn.decodedAtUs) {
                        const auto presentedAt=opennow_clock_us();
                        if(presentedAt>=drawn.decodedAtUs)
                            app_->media().renderUs.store(static_cast<unsigned>(presentedAt-drawn.decodedAtUs),std::memory_order_relaxed);
                    }
                }
            }
        }
        stopInputThread();
        if(ending_.joinable())ending_.join();
        app_.reset();
    }
private:
    void startApp() {
        stopInputThread();
        if(ending_.joinable())ending_.join(); // the decoder and audio output belong to one App at a time
        app_=std::make_unique<opennow::App>(*decoder_,audio_,device_);app_->start();
        startInputThread();
    }
    void startInputThread() {
        stopInput_.store(false,std::memory_order_relaxed);
        inputStreaming_.store(false,std::memory_order_relaxed);
        inputThread_=std::thread([this]{inputLoop();});
    }
    void stopInputThread() {
        stopInput_.store(true,std::memory_order_release);
        inputStreaming_.store(false,std::memory_order_release);
        if(inputWake_)SetEvent(inputWake_);
        if(inputThread_.joinable())inputThread_.join();
    }
    // Dedicated 250 Hz high-priority controller polling thread while streaming, decoupled from render VSync.
    void inputLoop() {
        init_apartment(apartment_type::multi_threaded);
        opennow_raise_thread_priority(2);
        HANDLE timer=CreateWaitableTimerExW(nullptr,nullptr,2 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */,TIMER_ALL_ACCESS);
        std::uint64_t rumbleEnd=0;
        while(!stopInput_.load(std::memory_order_acquire)) {
            if(!inputStreaming_.load(std::memory_order_acquire)) {
                if(rumbleEnd) {
                    const auto pads=Gamepad::Gamepads();
                    if(pads.Size())pads.GetAt(0).Vibration({});
                    rumbleEnd=0;
                }
                if(inputWake_)WaitForSingleObjectEx(inputWake_,50,FALSE);
                else std::this_thread::sleep_for(std::chrono::milliseconds(16));
                continue;
            }
            const auto now=opennow_clock_us();
            opennow::GamepadState pad;Gamepad device{nullptr};
            const auto pads=Gamepad::Gamepads();
            if(pads.Size()){device=pads.GetAt(0);pad=convert(device.GetCurrentReading(),inputDeadzone_.load(std::memory_order_relaxed));}
            constexpr std::uint16_t chord=opennow::padView|opennow::padMenu;
            const bool chordDown=(pad.buttons&chord)==chord;
            if(waitButtonsClear_.load(std::memory_order_acquire)) {
                if(pad.buttons==0)waitButtonsClear_.store(false,std::memory_order_release);
                else if(pad.connected)pad=neutralConnected();
            } else if(chordDown&&pad.connected) {
                pad=neutralConnected();
            }
            app_->input(pad);
            if(device) {
                if(const auto r=app_->takeRumble();r&&inputVibration_.load(std::memory_order_relaxed)) {
                    device.Vibration({r->lowFrequency/65535.0,r->highFrequency/65535.0,0,0});
                    rumbleEnd=now+r->durationMs*1000ull;
                } else if(rumbleEnd&&now>=rumbleEnd) {
                    device.Vibration({});rumbleEnd=0;
                }
            }
            if(timer) {
                LARGE_INTEGER due{};due.QuadPart=-40000LL; // 4 ms (250 Hz)
                if(SetWaitableTimerEx(timer,&due,0,nullptr,nullptr,nullptr,0))
                    WaitForSingleObjectEx(timer,10,FALSE);
                else std::this_thread::sleep_for(std::chrono::milliseconds(4));
            } else std::this_thread::sleep_for(std::chrono::milliseconds(4));
        }
        if(timer)CloseHandle(timer);
    }
    void suspending(const IInspectable&,const SuspendingEventArgs& args) {
        opennow_media_note("APP suspending");
        const auto deferral=args.SuspendingOperation().GetDeferral();
        stopInputThread();
        matchDisplay(0,0);
        renderer_->trim();
        // If this outlasts the time the console allows, the saved record ends the session next start.
        if(ending_.joinable())ending_.join();
        ending_=std::thread([app=std::move(app_),deferral]() mutable {app.reset();deferral.Complete();});
    }
    void switchTab(ConsoleTab tab) {
        if(ui_.tab==tab)return;
        ui_.tab=tab;ui_.selected=0;ui_.detailsOpen=false;ui_.accountOpen=false;
        if(tab==ConsoleTab::myGames)app_->setCatalogMode(opennow::CatalogMode::library);
        else if(tab==ConsoleTab::allGames)app_->setCatalogMode(opennow::CatalogMode::browse);
        else if(tab==ConsoleTab::search) {
            ui_.searchOnResults=false;
            app_->setCatalogMode(opennow::CatalogMode::search);
            if(!ui_.searchInput.empty())app_->search(ui_.searchInput);
        }
    }
    void control(const opennow::Snapshot& view,std::uint64_t now) {
        using opennow::Screen;
        opennow::GamepadState pad;Gamepad device{nullptr};
        const auto pads=Gamepad::Gamepads();
        if(pads.Size()){device=pads.GetAt(0);pad=convert(device.GetCurrentReading(),view.preferences.deadzone);}
        const std::uint16_t pressed=pad.buttons&~previous_;previous_=pad.buttons;
        const bool ltDown=(pad.triggers&0xffu)>=128u,rtDown=((pad.triggers>>8)&0xffu)>=128u;
        const bool ltPressed=ltDown&&!prevLT_,rtPressed=rtDown&&!prevRT_;
        prevLT_=ltDown;prevRT_=rtDown;

        const bool streaming=view.screen==Screen::streaming;
        // Switch HDMI to 120 Hz for 120 FPS streams or when 120 Hz tear-free VSync is selected on a 120 Hz display.
        const int targetFps=streaming?((view.preferences.sync==opennow::SyncMode::vsync120&&view.limits.device.display120)
            ?(view.streamFps>120?view.streamFps:120):view.streamFps):0;
        matchDisplay(targetFps,view.streamHeight);
        inputDeadzone_.store(view.preferences.deadzone,std::memory_order_relaxed);
        inputVibration_.store(view.preferences.vibration,std::memory_order_relaxed);

        // Rising edges + left stick with repeat delay (used by menus & in-game Quick Overlay).
        int dx=((pressed&opennow::padRight)?1:0)-((pressed&opennow::padLeft)?1:0);
        int dy=((pressed&opennow::padDown)?1:0)-((pressed&opennow::padUp)?1:0);
        const int sx=pad.lx>16000?1:pad.lx<-16000?-1:0,sy=pad.ly>16000?-1:pad.ly<-16000?1:0;
        if(!sx&&!sy)stickNext_=0;else if(now>=stickNext_){stickNext_=now+(stickNext_?140000:320000);dx+=sx;dy+=sy;}

        if(streaming) {
            ui_.detailsOpen=false;ui_.accountOpen=false;
            // View + Menu chord: tap opens Quick Latency Overlay; hold 1.5s exits immediately.
            constexpr std::uint16_t chord=opennow::padView|opennow::padMenu;
            const bool chordHeld=(pad.buttons&chord)==chord;
            if(chordHeld) {
                if(!holdSince_)holdSince_=now;
                else if(holdSince_!=UINT64_MAX&&now-holdSince_>1500000) {
                    holdSince_=UINT64_MAX;ui_.quickOverlayOpen=false;
                    inputStreaming_.store(false,std::memory_order_release);
                    app_->input({});app_->back();return;
                }
            } else {
                if(holdSince_&&holdSince_!=UINT64_MAX&&now-holdSince_<1500000) {
                    ui_.quickOverlayOpen=!ui_.quickOverlayOpen;ui_.quickRow=0;
                    if(ui_.quickOverlayOpen) {
                        inputStreaming_.store(false,std::memory_order_release);
                        // Keep the virtual controller connected (0x0101) with neutral sticks/buttons so games don't lose input state.
                        app_->input(pad.connected?neutralConnected():opennow::GamepadState{});
                    } else {
                        waitButtonsClear_.store(true,std::memory_order_release);
                    }
                }
                holdSince_=0;
            }
            const bool passthrough=!ui_.quickOverlayOpen;
            if(inputStreaming_.exchange(passthrough,std::memory_order_acq_rel)!=passthrough&&passthrough&&inputWake_)
                SetEvent(inputWake_);
            if(!ui_.quickOverlayOpen)return;
            // Navigate the In-Game Quick Latency Overlay
            ui_.quickRow=static_cast<unsigned>((static_cast<int>(ui_.quickRow)+(dy>0)-(dy<0)+4)%4);
            if(pressed&opennow::padB) {
                ui_.quickOverlayOpen=false;waitButtonsClear_.store(true,std::memory_order_release);
                inputStreaming_.store(true,std::memory_order_release);
                if(inputWake_)SetEvent(inputWake_);
                return;
            }
            if(pressed&opennow::padA) {
                if(ui_.quickRow==0) {
                    ui_.quickOverlayOpen=false;waitButtonsClear_.store(true,std::memory_order_release);
                    inputStreaming_.store(true,std::memory_order_release);
                    if(inputWake_)SetEvent(inputWake_);
                } else if(ui_.quickRow==1) {
                    auto p=view.preferences;p.stats=!p.stats;app_->setPreferences(p);
                } else if(ui_.quickRow==2) {
                    auto p=view.preferences;
                    opennow::change(p,opennow::Setting::lowLatencySync,1,view.limits,view.regions);
                    if(!(p==view.preferences))app_->setPreferences(p);
                } else if(ui_.quickRow==3) {
                    ui_.quickOverlayOpen=false;
                    inputStreaming_.store(false,std::memory_order_release);
                    app_->input({});app_->back();
                }
            }
            return;
        }
        // Not streaming: keep background 250 Hz thread asleep and zero out game input.
        waitButtonsClear_.store(false,std::memory_order_release);
        if(inputStreaming_.exchange(false,std::memory_order_acq_rel))app_->input({});
        ui_.quickOverlayOpen=false;holdSince_=0;

        if(view.screen!=Screen::library) {
            ui_.detailsOpen=false;ui_.accountOpen=false;
            if(view.canSignOut&&(pressed&opennow::padB))app_->signOut();
            else if(view.screen==Screen::signIn&&(pressed&opennow::padA)&&view.code.empty())app_->signIn();
            if((view.screen==Screen::launching||view.screen==Screen::error)&&(pressed&opennow::padB))app_->back();
            return;
        }

        const auto count=static_cast<unsigned>(view.games.size());
        if(!view.signedIn||ui_.selected>=count)ui_.selected=0;

        // Modal overlays take priority over underlying Console Mode navigation.
        if(ui_.detailsOpen) {
            if(pressed&(opennow::padB|opennow::padX))ui_.detailsOpen=false;
            else if(count&&(pressed&opennow::padA)){ui_.detailsOpen=false;app_->launch(ui_.selected);}
            return;
        }
        if(ui_.accountOpen) {
            if(pressed&(opennow::padB|opennow::padView))ui_.accountOpen=false;
            else if(pressed&opennow::padA){ui_.accountOpen=false;app_->signOut();}
            return;
        }

        // Global Console Mode shortcuts (OpenNOW style): LB/RB dock tabs, Menu toggles Settings.
        if(pressed&opennow::padRB) {
            switchTab(static_cast<ConsoleTab>((static_cast<unsigned>(ui_.tab)+1)%4));return;
        }
        if(pressed&opennow::padLB) {
            switchTab(static_cast<ConsoleTab>((static_cast<unsigned>(ui_.tab)+3)%4));return;
        }
        if(pressed&opennow::padMenu) {
            switchTab(ui_.tab==ConsoleTab::settings?ConsoleTab::myGames:ConsoleTab::settings);return;
        }

        // Settings tab
        if(ui_.tab==ConsoleTab::settings) {
            constexpr int rows=static_cast<int>(opennow::Setting::count);
            ui_.settingRow=static_cast<unsigned>((static_cast<int>(ui_.settingRow)+(dy>0)-(dy<0)+rows)%rows);
            if(dx) {
                auto preferences=view.preferences;
                opennow::change(preferences,static_cast<opennow::Setting>(ui_.settingRow),dx,view.limits,view.regions);
                if(!(preferences==view.preferences))app_->setPreferences(preferences);
            }
            if((pressed&opennow::padX)&&!view.measuring)app_->measureRegions();
            if(pressed&opennow::padB)switchTab(ConsoleTab::myGames);
            return;
        }

        // Search tab (4x10 keyboard + navigable results grid)
        if(ui_.tab==ConsoleTab::search) {
            if(!ui_.searchOnResults) {
                if(dx)ui_.keyCol=static_cast<unsigned>((static_cast<int>(ui_.keyCol)+(dx>0)-(dx<0)+static_cast<int>(consoleKeyboard::cols))%static_cast<int>(consoleKeyboard::cols));
                if(dy>0&&ui_.keyRow+1==consoleKeyboard::rows&&count) {ui_.searchOnResults=true;ui_.selected=0;return;}
                if(dy)ui_.keyRow=static_cast<unsigned>(std::clamp(static_cast<int>(ui_.keyRow)+(dy>0)-(dy<0),0,static_cast<int>(consoleKeyboard::rows)-1));
                if(pressed&opennow::padA) {
                    const char* k=consoleKeyboard::label(ui_.keyRow,ui_.keyCol);
                    if(std::strcmp(k,"DEL")==0){if(!ui_.searchInput.empty())ui_.searchInput.pop_back();}
                    else if(std::strcmp(k,"SPC")==0){if(ui_.searchInput.size()<48)ui_.searchInput.push_back(' ');}
                    else if(std::strcmp(k,"CLR")==0){ui_.searchInput.clear();app_->search({});}
                    else if(std::strcmp(k,"GO")==0){app_->search(ui_.searchInput);ui_.selected=0;}
                    else if(ui_.searchInput.size()<48)ui_.searchInput.push_back(k[0]);
                } else if(pressed&opennow::padX) {
                    if(!ui_.searchInput.empty())ui_.searchInput.pop_back();
                } else if(pressed&opennow::padY) {
                    app_->search(ui_.searchInput);ui_.selected=0;
                } else if(pressed&opennow::padB) {
                    if(!ui_.searchInput.empty())ui_.searchInput.pop_back();
                    else switchTab(ConsoleTab::myGames);
                }
                return;
            }
            // Navigating Search results
            if(dy<0&&ui_.selected<consoleGrid::columns){ui_.searchOnResults=false;return;}
            ui_.selected=consoleGrid::move(ui_.selected,count,dx,dy,false);
            if(count&&(pressed&opennow::padA))app_->launch(ui_.selected);
            else if(count&&(pressed&opennow::padX))ui_.detailsOpen=true;
            else if(pressed&opennow::padB)ui_.searchOnResults=false;
            else if(view.hasNext&&rtPressed){app_->page(1);ui_.selected=0;}
            else if(view.page&&ltPressed){app_->page(-1);ui_.selected=0;}
            return;
        }

        // My Games & All Games Console Mode grid
        const bool featured=view.page==0;
        ui_.selected=consoleGrid::move(ui_.selected,count,dx,dy,featured);
        if(count&&(pressed&opennow::padA))app_->launch(ui_.selected);
        else if(count&&(pressed&opennow::padX))ui_.detailsOpen=true;
        else if(pressed&opennow::padY)switchTab(ConsoleTab::search);
        else if(pressed&opennow::padView)ui_.accountOpen=true;
        else if(view.hasNext&&rtPressed){app_->page(1);ui_.selected=0;}
        else if(view.page&&ltPressed){app_->page(-1);ui_.selected=0;}
    }
    std::unique_ptr<Renderer> renderer_;std::unique_ptr<VideoDecoder> decoder_;AudioOutput audio_;
    std::unique_ptr<opennow::App> app_;std::thread ending_;
    std::thread inputThread_;HANDLE inputWake_=nullptr;
    std::atomic_bool stopInput_{false},inputStreaming_{false},inputVibration_{true},waitButtonsClear_{false};
    std::atomic_int inputDeadzone_{10};
    opennow::Device device_;UiState ui_;
    std::atomic_bool resumed_{false};bool closed_=false,streamingMode_=false,vrrPresentedOnce_=false;
    bool lastOverlayOpen_=false,lastStatsOn_=true,lastInputReady_=false;
    unsigned lastQuickRow_=0;opennow::SyncMode lastSync_=opennow::SyncMode::vsync;std::string lastStatsText_;
    std::uint16_t previous_=0;bool prevLT_=false,prevRT_=false;
    std::uint64_t holdSince_=0,stickNext_=0;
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
