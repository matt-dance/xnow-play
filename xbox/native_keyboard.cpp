// SPDX-License-Identifier: GPL-3.0-or-later
#include "native_keyboard.hpp"
#include "interface.hpp"
#include "platform.h"
#include <algorithm>
#include <windows.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.System.h>
using namespace winrt;
using namespace Windows::Foundation;
using namespace Windows::System;
using namespace Windows::UI::Core;
using namespace Windows::UI::Text::Core;
using namespace Windows::UI::ViewManagement;
namespace {
constexpr std::size_t maxChars=48;
std::wstring toWide(const std::string& s) {
    if(s.empty())return {};
    const int n=MultiByteToWideChar(CP_UTF8,0,s.data(),static_cast<int>(s.size()),nullptr,0);
    if(n<=0)return {};
    std::wstring out(static_cast<std::size_t>(n),L'\0');
    MultiByteToWideChar(CP_UTF8,0,s.data(),static_cast<int>(s.size()),out.data(),n);
    return out;
}
std::string toUtf8(const std::wstring& s) {
    if(s.empty())return {};
    const int n=WideCharToMultiByte(CP_UTF8,0,s.data(),static_cast<int>(s.size()),nullptr,0,nullptr,nullptr);
    if(n<=0)return {};
    std::string out(static_cast<std::size_t>(n),'\0');
    WideCharToMultiByte(CP_UTF8,0,s.data(),static_cast<int>(s.size()),out.data(),n,nullptr,nullptr);
    return out;
}
}
void NativeKeyboard::attach(CoreWindow const& window) try {
    window_=window;
    const auto manager=CoreTextServicesManager::GetForCurrentView();
    if(!manager)return;
    context_=manager.CreateEditContext();
    context_.InputPaneDisplayPolicy(CoreTextInputPaneDisplayPolicy::Manual);
    context_.InputScope(CoreTextInputScope::Search);
    context_.TextRequested([this](CoreTextEditContext const&,CoreTextTextRequestedEventArgs const& args) {
        const auto req=args.Request();
        const auto range=req.Range();
        const int len=static_cast<int>(text_.size());
        const int start=std::clamp(range.StartCaretPosition,0,len);
        const int end=std::clamp(range.EndCaretPosition,start,len);
        req.Text(hstring(text_.substr(static_cast<std::size_t>(start),static_cast<std::size_t>(end-start))));
    });
    context_.SelectionRequested([this](CoreTextEditContext const&,CoreTextSelectionRequestedEventArgs const& args) {
        const int pos=std::clamp(caret_,0,static_cast<int>(text_.size()));
        args.Request().Selection({pos,pos});
    });
    context_.TextUpdating([this](CoreTextEditContext const&,CoreTextTextUpdatingEventArgs const& args) {
        const auto range=args.Range();
        const int len=static_cast<int>(text_.size());
        const int start=std::clamp(range.StartCaretPosition,0,len);
        const int end=std::clamp(range.EndCaretPosition,start,len);
        std::wstring replacement(args.Text());
        // Strip control characters and enforce max search length.
        std::erase_if(replacement,[](wchar_t c){return c<0x20||c==0x7f;});
        const std::size_t kept=static_cast<std::size_t>(len-(end-start));
        if(kept+replacement.size()>maxChars)replacement.resize(kept<maxChars?maxChars-kept:0);
        text_.replace(static_cast<std::size_t>(start),static_cast<std::size_t>(end-start),replacement);
        caret_=std::clamp(args.NewSelection().EndCaretPosition,0,static_cast<int>(text_.size()));
        changed_=true;
        args.Result(CoreTextTextUpdatingResult::Succeeded);
    });
    context_.SelectionUpdating([this](CoreTextEditContext const&,CoreTextSelectionUpdatingEventArgs const& args) {
        caret_=std::clamp(args.Selection().EndCaretPosition,0,static_cast<int>(text_.size()));
        args.Result(CoreTextSelectionUpdatingResult::Succeeded);
    });
    context_.LayoutRequested([this](CoreTextEditContext const&,CoreTextLayoutRequestedEventArgs const& args) {
        const auto bounds=window_.Bounds();
        const float sx=bounds.Width/Interface::width,sy=bounds.Height/Interface::height;
        const Rect rect{bounds.X+boxX_*sx,bounds.Y+boxY_*sy,boxW_*sx,boxH_*sy};
        args.Request().LayoutBounds().ControlBounds(rect);
        args.Request().LayoutBounds().TextBounds(rect);
    });
    context_.FocusRemoved([this](auto const&,auto const&) {
        if(visible_){visible_=false;if(!submitted_)cancelled_=true;}
    });
    pane_=InputPane::GetForCurrentView();
    if(pane_) {
        pane_.Showing([this](InputPane const&,InputPaneVisibilityEventArgs const&){visible_=true;});
        pane_.Hiding([this](InputPane const&,InputPaneVisibilityEventArgs const&) {
            if(visible_){visible_=false;if(!submitted_)cancelled_=true;}
            if(context_)context_.NotifyFocusLeave();
        });
    }
    window_.KeyDown([this](CoreWindow const&,KeyEventArgs const& args) {
        if(!visible_)return;
        if(args.VirtualKey()==VirtualKey::Enter) {
            submitted_=true;args.Handled(true);hide();
        } else if(args.VirtualKey()==VirtualKey::Escape) {
            cancelled_=true;args.Handled(true);hide();
        }
    });
} catch(const hresult_error&) {
    opennow_media_note("KEYBOARD native InputPane unavailable");
}
void NativeKeyboard::show(const std::string& initialUtf8,float x,float y,float w,float h) try {
    if(!context_)return;
    boxX_=x;boxY_=y;boxW_=w;boxH_=h;
    const int oldLen=static_cast<int>(text_.size());
    text_=toWide(initialUtf8);
    if(text_.size()>maxChars)text_.resize(maxChars);
    caret_=static_cast<int>(text_.size());
    changed_=submitted_=cancelled_=false;
    context_.NotifyFocusEnter();
    context_.NotifyTextChanged({0,oldLen},caret_,{caret_,caret_});
    context_.NotifyLayoutChanged();
    if(pane_)pane_.TryShow();
    visible_=true;
} catch(const hresult_error&) {
    visible_=false;
}
void NativeKeyboard::hide() try {
    if(!visible_)return;
    visible_=false;
    if(pane_)pane_.TryHide();
    if(context_)context_.NotifyFocusLeave();
} catch(const hresult_error&) {
    visible_=false;
}
NativeKeyboard::Event NativeKeyboard::poll() {
    Event ev{changed_,submitted_,cancelled_,toUtf8(text_)};
    changed_=submitted_=cancelled_=false;
    return ev;
}
