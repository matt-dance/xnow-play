// SPDX-License-Identifier: GPL-3.0-or-later
// Native Xbox OS virtual keyboard integration via CoreTextEditContext + InputPane.
#pragma once
#include <string>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.UI.Text.Core.h>
#include <winrt/Windows.UI.ViewManagement.h>
class NativeKeyboard {
public:
    struct Event {
        bool changed=false,submitted=false,cancelled=false;
        std::string text;
    };
    void attach(winrt::Windows::UI::Core::CoreWindow const& window);
    void show(const std::string& initialUtf8,float boxX,float boxY,float boxW,float boxH);
    void hide();
    bool visible() const noexcept {return visible_;}
    Event poll();
private:
    winrt::Windows::UI::Core::CoreWindow window_{nullptr};
    winrt::Windows::UI::Text::Core::CoreTextEditContext context_{nullptr};
    winrt::Windows::UI::ViewManagement::InputPane pane_{nullptr};
    std::wstring text_;
    int caret_=0;
    float boxX_=128,boxY_=142,boxW_=1664,boxH_=64;
    bool visible_=false,changed_=false,submitted_=false,cancelled_=false;
};
