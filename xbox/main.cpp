// SPDX-License-Identifier: GPL-3.0-or-later
#include <unknwn.h> // before C++/WinRT, so its types interoperate with classic COM
#include "app.hpp"
#include "audio_output.hpp"
#include "console.hpp"
#include "navigation.hpp"
#include "library_grid.hpp"
#include "pad_gate.hpp"
#include "platform.h"
#include "diagnostics.hpp"
#include "renderer.hpp"
#include "video_decoder.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <mutex>
#include <thread>
#include <utility>
#include <winrt/Windows.ApplicationModel.Activation.h>
#include <winrt/Windows.ApplicationModel.Core.h>
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Gaming.Input.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.System.h>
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
struct Pad {Gamepad device{nullptr};opennow::GamepadState state;};
// A controller can disappear between any two of these calls.
Pad readPad(int deadzone) noexcept {
    try {
        const auto pads=Gamepad::Gamepads();
        if(pads.Size()){Pad pad;pad.device=pads.GetAt(0);pad.state=convert(pad.device.GetCurrentReading(),deadzone);return pad;}
    } catch(const hresult_error&) {}
    return {};
}
void vibrate(const Gamepad& device,const GamepadVibration& v) noexcept {
    try {if(device)device.Vibration(v);} catch(const hresult_error&) {}
}
// Whether the console was about to close the app for using too much memory.
void noteMemory(const char* when) noexcept {
    try {
        using Windows::System::MemoryManager;constexpr double mb=1024.0*1024;char note[96];
        std::snprintf(note,sizeof(note),"MEMORY %s: %.0f of %.0f MB",when,MemoryManager::AppMemoryUsage()/mb,MemoryManager::AppMemoryUsageLimit()/mb);
        opennow_media_note(note);
    } catch(const hresult_error&) {}
}
struct View:implements<View,IFrameworkViewSource,IFrameworkView> {
    IFrameworkView CreateView() {return *this;}
    void Initialize(const CoreApplicationView& view) {
        view.Activated([](auto&&,auto&&){CoreWindow::GetForCurrentThread().Activate();});
        CoreApplication::Suspending([this](auto&&,const SuspendingEventArgs& args) {
            std::lock_guard guard(suspendLock_);suspend_=args.SuspendingOperation().GetDeferral();suspending_=true;
        });
        CoreApplication::Resuming([this](auto&&,auto&&){resumed_=true;});
        inputWake_=CreateEventExW(nullptr,nullptr,0,EVENT_MODIFY_STATE|SYNCHRONIZE);
        createRenderer();
    }
    void SetWindow(const CoreWindow& window) {
        window.Closed([this](auto&&,auto&&){opennow_media_note("APP window closed");closed_=true;});
        window.PointerCursor(nullptr);
        window_=window;attachRenderer();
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
            if(streaming_&&decoder_)decoder_->waitForFrame(4); // returns as soon as a picture is decoded
            diagnostics::phase="events";
            dispatcher.ProcessEvents(CoreProcessEventsOption::ProcessAllIfPresent);
            if(suspending_.exchange(false))suspend();
            if(resumed_.exchange(false)&&!app_)startApp();
            if(app_)guardedStep();
            else std::this_thread::sleep_for(std::chrono::milliseconds(16)); // suspended: nothing may be drawn
        }
        stopInputThread();
        matchDisplay(0,0);
        if(ending_.joinable())ending_.join();
        app_.reset();
    }
private:
    void createRenderer() {
        renderer_=std::make_unique<Renderer>();
        decoder_=std::make_unique<VideoDecoder>(renderer_->device());
    }
    void attachRenderer() {
        device_=detectDevice();const auto size=displaySize(device_);
        renderer_->attach(reinterpret_cast<::IUnknown*>(get_abi(window_)),size.width,size.height);
    }
    // Drawing can fail for a moment while the TV changes modes, and for good when the graphics device is lost.
    // Neither may close the app.
    void guardedStep() {
        constexpr HRESULT recreateTarget=static_cast<HRESULT>(0x8899000C); // D2DERR_RECREATE_TARGET
        HRESULT code=S_OK;
        try {
            step();failingSince_=0;
            if(rebuilds_&&opennow_clock_us()-rebuiltAt_>60000000)rebuilds_=0;
            return;
        } catch(...) {code=to_hresult();}
        const auto now=opennow_clock_us();const bool lost=renderer_->deviceLost();
        if(!failingSince_) {
            failingSince_=now;char note[144];
            std::snprintf(note,sizeof(note),"RENDER failed hr=0x%08x device lost=%d phase=%s",static_cast<unsigned>(code),lost?1:0,diagnostics::phase);opennow_media_note(note);
        }
        if(lost||code==recreateTarget||now-failingSince_>5000000)rebuild();
        else std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
    void rebuild() {
        if(++rebuilds_>3)throw hresult_error(DXGI_ERROR_DEVICE_REMOVED,L"The graphics device keeps failing");
        opennow_media_note("RENDER starting again");
        stopInputThread();
        if(ending_.joinable())ending_.join();
        app_.reset(); // ends a running game; the decoder belongs to the lost device
        matchDisplay(0,0);displayMode_={};
        for(int tries=0;;++tries) {
            decoder_.reset();renderer_.reset();
            try {createRenderer();attachRenderer();break;}
            catch(const hresult_error&) {if(tries==9)throw;}
            std::this_thread::sleep_for(std::chrono::milliseconds(300)); // the driver may still be restarting
        }
        failingSince_=0;rebuiltAt_=opennow_clock_us();
        startApp();
    }
    void startApp() {
        stopInputThread();
        if(ending_.joinable())ending_.join(); // the decoder and audio output belong to one App at a time
        refreshDisplay(device_);nextDisplayCheck_=0;device_.vrr=renderer_->tearingSupported(); // the TV may have changed while suspended
        navigation_={};streaming_=false;
        app_=std::make_unique<opennow::App>(*decoder_,audio_,device_);app_->start();
        startInputThread();
    }
    // Record menu transitions without game titles, search text, addresses or account data.
    struct Menu {
        ConsoleTab tab{};Dialog dialog{};
        unsigned page=0,count=0,row=0;
        bool loading=false,failed=false;
        bool operator==(const Menu&) const=default;
    };
    Menu menu_{};
    std::uint64_t nextMemory_=0;
    void traceMenu(const opennow::Snapshot& view,std::uint64_t now) {
        if(view.screen!=opennow::Screen::library){nextMemory_=0;return;}
        const auto& ui=navigation_.ui();
        const Menu menu{ui.tab,ui.dialog,view.page,static_cast<unsigned>(view.games.size()),
            ui.tab==ConsoleTab::settings?ui.settingRow:consoleGrid::cellOf(ui.selected,!view.page&&ui.tab!=ConsoleTab::search).row,
            view.catalogLoading,view.catalogFailed};
        if(!nextMemory_||menu!=menu_) {
            constexpr const char* tabs[]={"library","browse","search","settings"};
            char line[144];
            std::snprintf(line,sizeof(line),"MENU %s page=%u items=%u row=%u dialog=%u loading=%d failed=%d",
                tabs[static_cast<unsigned>(menu.tab)],menu.page,menu.count,menu.row,
                static_cast<unsigned>(menu.dialog),menu.loading,menu.failed);
            opennow_media_note(line);menu_=menu;
        }
        if(now>=nextMemory_){noteMemory("menus");nextMemory_=now+15000000;}
    }
    void step() {
        diagnostics::phase="snapshot";
        const auto now=opennow_clock_us();auto view=app_->snapshot();
        // Avoid enumerating modes in the normal playback loop once HDMI has settled.
        const bool check=now>=nextDisplayCheck_&&(!streaming_||now<settleUntil_||navigation_.ui().quickMenu);
        if(check) {
            diagnostics::phase="HDMI";
            refreshDisplay(device_);
            const auto size=displaySize(device_);
            renderer_->resize(size.width,size.height);
            nextDisplayCheck_=now+3000000;
        }
        diagnostics::phase="navigation";
        view.limits.device=device_;
        inputDeadzone_.store(view.preferences.deadzone,std::memory_order_relaxed);
        inputVibration_.store(view.preferences.vibration,std::memory_order_relaxed);
        const auto pad=readPad(view.preferences.deadzone).state;
        passThrough(navigation_.update(view,pad,now,*app_),pad);
        traceMenu(view,now);
        const bool streaming=view.screen==opennow::Screen::streaming,started=streaming&&!streaming_;
        if(streaming!=streaming_)noteMemory(started?"game shown":"game left");
        streaming_=streaming;
        // At 120 Hz a finished picture waits half as long for the TV, whatever the game's own rate.
        const bool fast=view.limits.device.display120&&view.preferences.sync!=opennow::SyncMode::vsync;
        const std::pair mode{!streaming?0:fast?std::max(120,view.streamFps):view.streamFps,streaming?view.streamHeight:0};
        if(mode!=displayMode_||check) {
            if(mode!=displayMode_){nextDisplayCheck_=now+1000000;settleUntil_=now+15000000;}
            diagnostics::phase="HDMI";displayMode_=mode;matchDisplay(mode.first,mode.second);
        }
        // Showing the same picture again would only make the next one wait.
        if(streaming&&!started&&!decoder_->hasFrame()&&!renderer_->overlayChanged(view,navigation_.ui(),now)&&now<drawnAt_+500000)return;
        const auto drawn=renderer_->draw(view,navigation_.ui(),*decoder_,now);drawnAt_=now;
        if(!drawn.freshFrame)return;
        ++app_->media().presented;
        if(const auto shown=opennow_clock_us();drawn.decodedAtUs&&shown>=drawn.decodedAtUs)
            app_->media().renderUs.store(static_cast<unsigned>(shown-drawn.decodedAtUs),std::memory_order_relaxed);
    }
    // Decides whether the controller drives the game. The lock keeps an older reading from arriving after the neutral one.
    void passThrough(bool on,const opennow::GamepadState& pad) {
        std::lock_guard guard(gateLock_);
        if(gate_.isOpen()==on)return;
        if(on){gate_.open(pad.buttons);if(inputWake_)SetEvent(inputWake_);return;}
        opennow::GamepadState neutral;neutral.connected=pad.connected; // still connected, or games pause or lose it
        gate_.close();app_->input(neutral);
    }
    void startInputThread() {
        stopInput_.store(false,std::memory_order_relaxed);
        inputThread_=std::thread([this]{inputLoop();});
    }
    void stopInputThread() {
        stopInput_.store(true,std::memory_order_release);
        if(inputWake_)SetEvent(inputWake_);
        if(inputThread_.joinable())inputThread_.join();
        std::lock_guard guard(gateLock_);gate_.close();
    }
    // Dedicated 250 Hz high-priority controller polling thread while streaming, decoupled from render VSync.
    void inputLoop() {
        diagnostics::phase="controller";
        init_apartment(apartment_type::multi_threaded);
        opennow_raise_thread_priority(2);
        HANDLE timer=CreateWaitableTimerExW(nullptr,nullptr,2 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */,TIMER_ALL_ACCESS);
        std::uint64_t rumbleEnd=0,padRefreshAt=0;Gamepad rumbling{nullptr},cachedPad{nullptr};
        const auto quiet=[&]{if(rumbleEnd){vibrate(rumbling,{});rumbling=nullptr;rumbleEnd=0;}};
        while(!stopInput_.load(std::memory_order_acquire)) {
            bool playing=false;
            {std::lock_guard guard(gateLock_);playing=gate_.isOpen();}
            if(!playing) {
                quiet();cachedPad=nullptr;padRefreshAt=0;
                if(inputWake_)WaitForSingleObjectEx(inputWake_,200,FALSE);
                else std::this_thread::sleep_for(std::chrono::milliseconds(16));
                continue;
            }
            const auto now=opennow_clock_us();
            const int deadzone=inputDeadzone_.load(std::memory_order_relaxed);
            Pad pad{};
            if(cachedPad&&now<padRefreshAt) {
                try {pad.device=cachedPad;pad.state=convert(cachedPad.GetCurrentReading(),deadzone);}
                catch(const hresult_error&) {cachedPad=nullptr;}
            }
            if(!cachedPad||now>=padRefreshAt) {
                pad=readPad(deadzone);cachedPad=pad.device;padRefreshAt=now+1000000;
            }
            {
                std::lock_guard guard(gateLock_);playing=gate_.isOpen();
                if(playing)app_->input(gate_.filter(pad.state));
            }
            if(!playing)continue;
            if(const auto r=app_->takeRumble();r&&pad.device&&inputVibration_.load(std::memory_order_relaxed)) {
                vibrate(pad.device,{r->lowFrequency/65535.0,r->highFrequency/65535.0,0,0});
                rumbling=pad.device;rumbleEnd=now+r->durationMs*1000ull;
            } else if(rumbleEnd&&now>=rumbleEnd)quiet();
            if(timer) {
                LARGE_INTEGER due{};due.QuadPart=-40000LL; // 4 ms (250 Hz)
                if(SetWaitableTimerEx(timer,&due,0,nullptr,nullptr,nullptr,0))
                    WaitForSingleObjectEx(timer,10,FALSE);
                else std::this_thread::sleep_for(std::chrono::milliseconds(4));
            } else std::this_thread::sleep_for(std::chrono::milliseconds(4));
        }
        quiet();
        if(timer)CloseHandle(timer);
    }
    void suspend() {
        opennow_media_note("APP suspending");
        SuspendingDeferral deferral{nullptr};
        {std::lock_guard guard(suspendLock_);std::swap(deferral,suspend_);}
        stopInputThread();
        matchDisplay(0,0);displayMode_={};
        renderer_->trim();
        // If this outlasts the time the console allows, the saved record ends the session next start.
        if(ending_.joinable())ending_.join();
        ending_=std::thread([app=std::move(app_),deferral]() mutable {
            diagnostics::phase="suspend";app.reset();
            try {if(deferral)deferral.Complete();}
            catch(const hresult_error&){opennow_media_note("APP suspend deferral expired");}
        });
    }
    std::unique_ptr<Renderer> renderer_;std::unique_ptr<VideoDecoder> decoder_;AudioOutput audio_;
    std::unique_ptr<opennow::App> app_;std::thread ending_;
    std::thread inputThread_;HANDLE inputWake_=nullptr;
    std::atomic_bool stopInput_{false},inputVibration_{true};std::atomic_int inputDeadzone_{8};
    std::mutex gateLock_;PadGate gate_;
    std::mutex suspendLock_;SuspendingDeferral suspend_{nullptr};
    std::atomic_bool suspending_{false},resumed_{false};
    CoreWindow window_{nullptr};
    std::uint64_t failingSince_=0,rebuiltAt_=0,nextDisplayCheck_=0,settleUntil_=0;unsigned rebuilds_=0;
    opennow::Device device_;Navigation navigation_;
    bool closed_=false,streaming_=false;std::uint64_t drawnAt_=0;std::pair<int,int> displayMode_{};
};
// Only log relative addresses within this executable. Match them against this build's linker map.
extern "C" IMAGE_DOS_HEADER __ImageBase;
LONG WINAPI crashed(EXCEPTION_POINTERS* info) {
    if(!info||!info->ExceptionRecord)return EXCEPTION_CONTINUE_SEARCH;
    const auto* record=info->ExceptionRecord;char note[160];
    const auto base=reinterpret_cast<std::uintptr_t>(&__ImageBase);
    const auto* headers=reinterpret_cast<const IMAGE_NT_HEADERS*>(base+__ImageBase.e_lfanew);
    const auto offset=reinterpret_cast<std::uintptr_t>(record->ExceptionAddress)-base;
    std::snprintf(note,sizeof(note),"exception 0x%08lx XNOW offset=0x%llx thread=%lu phase=%s",static_cast<unsigned long>(record->ExceptionCode),
        static_cast<unsigned long long>(offset<headers->OptionalHeader.SizeOfImage?offset:0),GetCurrentThreadId(),diagnostics::phase);
    opennow_fatal_note(note);return EXCEPTION_CONTINUE_SEARCH;
}
}
int __stdcall wWinMain(HINSTANCE,HINSTANCE,PWSTR,int) {
    init_apartment();
    // LocalState is where Device Portal's file explorer finds the log.
    opennow_set_paths(to_string(Windows::Storage::ApplicationData::Current().LocalFolder().Path()).c_str(),
                      to_string(Package::Current().InstalledLocation().Path()).c_str());
    opennow_open_log("xnow.log",0);
    const auto version=Package::Current().Id().Version();char note[64];
    std::snprintf(note,sizeof(note),"APP start %u.%u.%u.%u",version.Major,version.Minor,version.Build,version.Revision);opennow_media_note(note);
    SetUnhandledExceptionFilter(crashed);
    std::set_terminate([]{
        char line[128];std::snprintf(line,sizeof(line),"terminate thread=%lu phase=%s",GetCurrentThreadId(),diagnostics::phase);
        opennow_fatal_note(line);std::abort();
    });
    try {CoreApplication::Run(make<View>());}
    catch(const hresult_error& e){char text[256];std::snprintf(text,sizeof(text),"hr=0x%08x %s",static_cast<unsigned>(e.code().value),to_string(e.message()).c_str());opennow_fatal_note(text);return 1;}
    catch(const std::exception& e){opennow_fatal_note(e.what());return 1;}
    opennow_media_note("APP exit");
    return 0;
}
