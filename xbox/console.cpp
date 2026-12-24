// SPDX-License-Identifier: GPL-3.0-or-later
#include "console.hpp"
#include "platform.h"
#include <algorithm>
#include <cstdio>
#include <windows.h> // the next header does not include it itself
#include <gamingdeviceinformation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Display.Core.h>
using namespace winrt::Windows::Graphics::Display::Core;
namespace {
bool switched=false;
bool fast(const HdmiDisplayMode& m) {return m.RefreshRate()>119&&m.RefreshRate()<121;}
}
opennow::Device detectDevice() {
    opennow::Device device;GAMING_DEVICE_MODEL_INFORMATION info{};
    if(SUCCEEDED(GetGamingDeviceModelInformation(&info))) {
        // GAMING_DEVICE_DEVICE_ID values, by number so older SDK headers also build.
        const auto id=static_cast<unsigned long>(info.deviceId);
        if(id==0x1D27FABB)device.console=opennow::Console::seriesS;
        if(id==0x2F7A3DFF||id==0xDE8A5661)device.console=opennow::Console::seriesX; // retail, devkit
    }
    unsigned modes=0;device.display120=false;
    try {
        if(const auto hdmi=HdmiDisplayInformation::GetForCurrentView()) // null on a PC
            for(const auto& m:hdmi.GetSupportedDisplayModes()){++modes;device.display120|=fast(m);}
    } catch(const winrt::hresult_error&) {} // the TV is changing modes
    const auto size=displaySize();char note[160];
    std::snprintf(note,sizeof(note),"DEVICE %s id=0x%08lx display=%ux%u modes=%u 120Hz=%d",opennow::consoleName(device.console),static_cast<unsigned long>(info.deviceId),size.width,size.height,modes,device.display120);
    opennow_media_note(note);return device;
}
DisplaySize displaySize() {
    DisplaySize size;
    try {
        if(const auto hdmi=HdmiDisplayInformation::GetForCurrentView())if(const auto m=hdmi.GetCurrentDisplayMode()) {
            size.width=std::clamp(m.ResolutionWidthInRawPixels(),1920u,3840u);size.height=std::clamp(m.ResolutionHeightInRawPixels(),1080u,2160u);
        }
    } catch(const winrt::hresult_error&) {}
    return size;
}
void matchDisplay(int fps,int height) try {
    const auto hdmi=HdmiDisplayInformation::GetForCurrentView();if(!hdmi)return;
    if(fps<=60) {
        if(switched){switched=false;hdmi.SetDefaultDisplayModeAsync();opennow_media_note("DISPLAY back to the console's own mode");}
        return;
    }
    const auto current=hdmi.GetCurrentDisplayMode();
    if(switched||(current&&fast(current)))return;
    HdmiDisplayMode best{nullptr};
    const auto cost=[height](const HdmiDisplayMode& m) {
        // The smallest mode that shows every line of the stream, else the largest there is. SDR before HDR.
        const int lines=static_cast<int>(m.ResolutionHeightInRawPixels());
        return (lines>=height?lines:100000-lines)*4+(m.IsSmpte2084Supported()?1:0)+(m.ColorSpace()==HdmiDisplayColorSpace::BT2020?2:0);
    };
    for(const auto& m:hdmi.GetSupportedDisplayModes())if(fast(m)&&(!best||cost(m)<cost(best)))best=m;
    if(!best)return;
    switched=true;char note[96];
    std::snprintf(note,sizeof(note),"DISPLAY requesting %ux%u at %.2f Hz",best.ResolutionWidthInRawPixels(),best.ResolutionHeightInRawPixels(),best.RefreshRate());opennow_media_note(note);
    hdmi.RequestSetCurrentDisplayModeAsync(best).Completed([](const auto& operation,auto status) {
        bool ok=false;if(status==winrt::Windows::Foundation::AsyncStatus::Completed)ok=operation.GetResults();
        opennow_media_note(ok?"DISPLAY 120 Hz accepted":"DISPLAY 120 Hz refused");
    });
} catch(const winrt::hresult_error& e) {
    char note[80];std::snprintf(note,sizeof(note),"DISPLAY change failed hr=0x%08x",static_cast<unsigned>(e.code().value));opennow_media_note(note);
}
