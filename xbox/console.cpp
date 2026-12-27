// SPDX-License-Identifier: GPL-3.0-or-later
#include "console.hpp"
#include "display_modes.hpp"
#include "platform.h"
#include <algorithm>
#include <cstdio>
#include <utility>
#include <windows.h>
#include <gamingdeviceinformation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Display.Core.h>
using namespace winrt::Windows::Graphics::Display::Core;
namespace {
using winrt::Windows::Foundation::AsyncStatus;
winrt::Windows::Foundation::IAsyncOperation<bool> pending{nullptr};
bool switched=false;
unsigned attempts=0;
int lastFps=0,lastHeight=0;bool lastHdr=false;
display::Mode readMode(const HdmiDisplayMode& m) {
    const bool hdrCap=m.IsSmpte2084Supported();
    const bool hdrNow=hdrCap&&m.ColorSpace()==HdmiDisplayColorSpace::BT2020;
    return {m.ResolutionWidthInRawPixels(),m.ResolutionHeightInRawPixels(),m.RefreshRate(),hdrCap,hdrNow};
}
void report(const char* what,const winrt::hresult_error& e) {
    char note[100];std::snprintf(note,sizeof(note),"DISPLAY %s hr=0x%08x",what,static_cast<unsigned>(e.code().value));
    opennow_media_note(note);
}
}
opennow::Device detectDevice() {
    opennow::Device device;GAMING_DEVICE_MODEL_INFORMATION info{};
    if(SUCCEEDED(GetGamingDeviceModelInformation(&info))) {
        const auto id=static_cast<unsigned long>(info.deviceId);
        if(id==0x1D27FABB)device.console=opennow::Console::seriesS;
        if(id==0x2F7A3DFF||id==0xDE8A5661)device.console=opennow::Console::seriesX;
    }
    device.display120=false;
    refreshDisplay(device);
    return device;
}
void refreshDisplay(opennow::Device& device) try {
    const auto hdmi=HdmiDisplayInformation::GetForCurrentView();
    if(!hdmi)return;
    auto next=device;
    next.display4k=next.display120=next.display4k120=next.displayHdr=next.outputHdr=false;
    unsigned count=0;
    // Some consoles expose the active mode even when the advertised list is empty.
    next.outputWidth=next.outputHeight=next.outputHz=0;
    try {
        const auto current=hdmi.GetCurrentDisplayMode();
        if(current)display::observe(next,readMode(current),true);
    } catch(const winrt::hresult_error& e){report("active mode failed",e);}
    try {
        for(const auto& m:hdmi.GetSupportedDisplayModes()){++count;display::observe(next,readMode(m));}
    } catch(const winrt::hresult_error& e){report("mode enumeration failed",e);count=0;}
    if(!count) {
        // An empty list during a mode change is not a negative capability report.
        next.display4k|=device.display4k;next.display120|=device.display120;next.display4k120|=device.display4k120;next.displayHdr|=device.displayHdr;
    }
    if(!count&&!next.outputHeight)return;
    if(next!=device) {
        device=next;
        char note[180];
        std::snprintf(note,sizeof(note),"DEVICE %s output=%ux%u@%u%s modes=%u 120Hz=%d 4K=%d 4K120=%d HDR=%d",
            opennow::consoleName(device.console),device.outputWidth,device.outputHeight,device.outputHz,device.outputHdr?" HDR":"",
            count,device.display120,device.display4k,device.display4k120,device.displayHdr);
        opennow_media_note(note);
    }
} catch(const winrt::hresult_error& e){report("read failed",e);}
DisplaySize displaySize(const opennow::Device& d) {
    return {std::clamp(d.outputWidth,1920u,3840u),std::clamp(d.outputHeight,1080u,2160u)};
}
// Poll on the UI thread, never wait for HDMI or update state from a completion thread.
void matchDisplay(int fps,int height,bool hdr) try {
    const bool restore=!height||(!hdr&&height<2160&&fps<=60);
    if(fps!=lastFps||height!=lastHeight||hdr!=lastHdr){attempts=0;lastFps=fps;lastHeight=height;lastHdr=hdr;}
    if(pending) {
        const auto status=pending.Status();
        if(status==AsyncStatus::Started&&!restore)return;
        auto operation=std::exchange(pending,nullptr);
        if(status==AsyncStatus::Started){operation.Cancel();switched=true;}
        else if(status==AsyncStatus::Completed&&operation.GetResults()) {
            switched=true;opennow_media_note("DISPLAY switch accepted");
        } else opennow_media_note("DISPLAY switch refused");
    }
    if(restore)attempts=0;
    if(restore&&!switched)return;
    if(!restore&&attempts>=3)return;
    const auto hdmi=HdmiDisplayInformation::GetForCurrentView();if(!hdmi)return;
    if(restore){
        hdmi.SetDefaultDisplayModeAsync();switched=false;opennow_media_note("DISPLAY restoring console mode");return;
    }
    const auto current=hdmi.GetCurrentDisplayMode();
    const auto active=current?readMode(current):display::Mode{};
    const bool hdrOk=hdr?active.hdrActive:!active.hdrActive;
    if(hdrOk) {
        if(height>=2160&&active.uhd()&&active.hz>=59&&(fps<=60||active.fast()))return;
        if(height<2160&&fps>60&&active.fast()&&static_cast<int>(active.height)>=height)return;
        if(height<2160&&fps<=60&&active.hz>=59&&static_cast<int>(active.height)>=height)return;
    }
    HdmiDisplayMode best{nullptr};
    int score=hdrOk?display::rank(active,fps,height,hdr)*4:-1;
    for(const auto& m:hdmi.GetSupportedDisplayModes()) {
        const auto mode=readMode(m);
        if(fps<=60&&mode.fast())continue;
        const int rank=display::rank(mode,fps,height,hdr);
        if(rank<0)continue;
        const int value=hdr
            ?rank*4+(m.ColorSpace()==HdmiDisplayColorSpace::BT2020?2:0)+(m.BitsPerPixel()>=30?1:0)
            :rank*4-(m.IsSmpte2084Supported()?1:0)-(m.ColorSpace()==HdmiDisplayColorSpace::BT2020?2:0);
        if(value>score){score=value;best=m;}
    }
    if(!best)return;
    char note[120];++attempts;
    std::snprintf(note,sizeof(note),"DISPLAY requesting %ux%u at %.2f Hz%s attempt %u",best.ResolutionWidthInRawPixels(),
        best.ResolutionHeightInRawPixels(),best.RefreshRate(),hdr?" HDR10":"",attempts);opennow_media_note(note);
    pending=hdmi.RequestSetCurrentDisplayModeAsync(best,hdr?HdmiDisplayHdrOption::Eotf2084:HdmiDisplayHdrOption::None);
} catch(const winrt::hresult_error& e){report("change failed",e);}
