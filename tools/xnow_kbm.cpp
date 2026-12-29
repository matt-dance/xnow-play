// SPDX-License-Identifier: GPL-3.0-or-later
// Ultra-low-latency native keyboard & mouse sender for XNOW Play over encrypted local UDP.
// Supports Windows (Raw Input), macOS (CGEventTap), and Linux (evdev).
#include "input/lan_input.hpp"
#include "platform.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__)
#include <ApplicationServices/ApplicationServices.h>
#include <CoreFoundation/CoreFoundation.h>
#include <unistd.h>
#elif defined(__linux__)
#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif

namespace {

std::atomic_bool gStop{false};

void onSignal(int) { gStop.store(true, std::memory_order_release); }

std::string defaultHostName() {
    char buf[64]{};
#ifdef _WIN32
    DWORD len = static_cast<DWORD>(sizeof(buf) - 1);
    if (GetComputerNameA(buf, &len) && len > 0) return std::string(buf, len);
#else
    if (gethostname(buf, sizeof(buf) - 1) == 0 && buf[0]) {
        std::string s(buf);
        const auto dot = s.find('.');
        return dot == std::string::npos ? s : s.substr(0, dot);
    }
#endif
    return "Computer";
}

void printUsage() {
    std::puts(
        "xnow-kbm - Ultra-low-latency keyboard & mouse bridge for XNOW Play\n\n"
        "Usage: xnow-kbm [options]\n"
        "  --host <ip>      Connect directly to console IP (skips LAN auto-discovery)\n"
        "  --port <port>    Console UDP port (default: 47999)\n"
        "  --pin <4-digits> 4-digit pairing PIN shown on Xbox\n"
        "  --name <label>   Sender label shown on Xbox (default: hostname)\n"
        "  --ping           Measure encrypted LAN round-trip latency and exit\n"
        "  --help           Show this help\n");
}

struct KeyMapEntry {
    std::uint16_t vk;
    std::uint16_t scan;
};

#ifdef _WIN32
int runWindowsCapture(opennow::lan::Sender& sender) {
    struct State {
        opennow::lan::Sender* sender = nullptr;
        std::uint8_t modifiers = 0;
        bool rightCtrlHeld = false;
        RECT savedClip{};
        bool clipped = false;
        bool hidden = false;
        std::uint64_t nextPing = 0;
    } st;
    st.sender = &sender;
    st.nextPing = opennow_clock_us() + 1000000;

    WNDCLASSW wc{};
    wc.lpfnWndProc = [](HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
        auto* s = reinterpret_cast<State*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            return TRUE;
        }
        if (!s) return DefWindowProcW(hwnd, msg, wp, lp);
        if (msg == WM_TIMER) {
            if (gStop.load(std::memory_order_acquire)) { PostQuitMessage(0); return 0; }
            double rtt = 0;
            s->sender->ping(250, rtt);
            return 0;
        }
        if (msg == WM_INPUT) {
            UINT size = 0;
            GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, nullptr, &size, sizeof(RAWINPUTHEADER));
            if (size == 0 || size > 256) return 0;
            std::uint8_t rawBuf[256];
            if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, rawBuf, &size, sizeof(RAWINPUTHEADER)) != size)
                return 0;
            const auto* raw = reinterpret_cast<const RAWINPUT*>(rawBuf);
            if (raw->header.dwType == RIM_TYPEMOUSE) {
                const auto& m = raw->data.mouse;
                opennow::lan::LanEvent evs[8];
                std::size_t n = 0;
                if ((m.usFlags & MOUSE_MOVE_ABSOLUTE) == 0 && (m.lLastX || m.lLastY)) {
                    auto& e = evs[n++];
                    e.kind = opennow::lan::EventKind::mouseMove;
                    e.a = static_cast<std::uint16_t>(static_cast<std::int16_t>(std::clamp<LONG>(m.lLastX, -32768, 32767)));
                    e.b = static_cast<std::uint16_t>(static_cast<std::int16_t>(std::clamp<LONG>(m.lLastY, -32768, 32767)));
                }
                const auto pushBtn = [&](USHORT downFlag, USHORT upFlag, std::uint8_t btn) {
                    if (n < 8 && (m.usButtonFlags & downFlag)) {
                        evs[n++] = {opennow::lan::EventKind::mouseButton, 1, 0, btn, 0, 0};
                    }
                    if (n < 8 && (m.usButtonFlags & upFlag)) {
                        evs[n++] = {opennow::lan::EventKind::mouseButton, 0, 0, btn, 0, 0};
                    }
                };
                pushBtn(RI_MOUSE_LEFT_BUTTON_DOWN, RI_MOUSE_LEFT_BUTTON_UP, 1);
                pushBtn(RI_MOUSE_MIDDLE_BUTTON_DOWN, RI_MOUSE_MIDDLE_BUTTON_UP, 2);
                pushBtn(RI_MOUSE_RIGHT_BUTTON_DOWN, RI_MOUSE_RIGHT_BUTTON_UP, 3);
                pushBtn(RI_MOUSE_BUTTON_4_DOWN, RI_MOUSE_BUTTON_4_UP, 4);
                pushBtn(RI_MOUSE_BUTTON_5_DOWN, RI_MOUSE_BUTTON_5_UP, 5);
                if (n < 8 && (m.usButtonFlags & RI_MOUSE_WHEEL)) {
                    const auto delta = static_cast<std::int16_t>(m.usButtonData);
                    evs[n++] = {opennow::lan::EventKind::mouseWheel, 0, 0, 0, 0, static_cast<std::uint16_t>(delta)};
                }
                if (n < 8 && (m.usButtonFlags & RI_MOUSE_HWHEEL)) {
                    const auto delta = static_cast<std::int16_t>(m.usButtonData);
                    evs[n++] = {opennow::lan::EventKind::mouseWheel, 0, 0, 0, static_cast<std::uint16_t>(delta), 0};
                }
                if (n > 0) s->sender->sendEvents(evs, n);
            } else if (raw->header.dwType == RIM_TYPEKEYBOARD) {
                const auto& k = raw->data.keyboard;
                const bool down = (k.Flags & RI_KEY_BREAK) == 0;
                const bool e0 = (k.Flags & RI_KEY_E0) != 0;
                std::uint16_t vk = k.VKey;
                if (vk == 255) return 0;
                std::uint16_t scan = k.MakeCode;
                if (e0) scan |= 0xE000u;
                if (vk == VK_CONTROL && e0) s->rightCtrlHeld = down;
                if (vk == VK_SHIFT) s->modifiers = down ? (s->modifiers | opennow::modifierShift) : (s->modifiers & ~opennow::modifierShift);
                if (vk == VK_CONTROL) s->modifiers = down ? (s->modifiers | opennow::modifierCtrl) : (s->modifiers & ~opennow::modifierCtrl);
                if (vk == VK_MENU) s->modifiers = down ? (s->modifiers | opennow::modifierAlt) : (s->modifiers & ~opennow::modifierAlt);
                if (down && vk == VK_ESCAPE && s->rightCtrlHeld) {
                    PostQuitMessage(0);
                    return 0;
                }
                s->sender->sendKey(vk, scan, s->modifiers, down);
            }
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    };
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"XnowKbmRawInput";
    RegisterClassW(&wc);

    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"XNOW KBM", WS_OVERLAPPEDWINDOW,
                                0, 0, 200, 120, nullptr, nullptr, wc.hInstance, &st);
    if (!hwnd) {
        std::fprintf(stderr, "Failed to create raw input window.\n");
        return 1;
    }
    RAWINPUTDEVICE devs[2]{};
    devs[0] = {0x01, 0x02, RIDEV_INPUTSINK, hwnd}; // Mouse
    devs[1] = {0x01, 0x06, RIDEV_INPUTSINK, hwnd}; // Keyboard
    if (!RegisterRawInputDevices(devs, 2, sizeof(RAWINPUTDEVICE))) {
        std::fprintf(stderr, "RegisterRawInputDevices failed.\n");
        DestroyWindow(hwnd);
        return 1;
    }
    GetClipCursor(&st.savedClip);
    RECT lockRect{GetSystemMetrics(SM_CXSCREEN) / 2, GetSystemMetrics(SM_CYSCREEN) / 2,
                  GetSystemMetrics(SM_CXSCREEN) / 2 + 1, GetSystemMetrics(SM_CYSCREEN) / 2 + 1};
    st.clipped = ClipCursor(&lockRect) != FALSE;
    ShowCursor(FALSE);
    st.hidden = true;
    SetTimer(hwnd, 1, 1000, nullptr);
    std::puts("Capturing mouse & keyboard (Windows Raw Input). Press Right-Ctrl + Esc to release & quit.");

    MSG msg{};
    while (!gStop.load(std::memory_order_acquire) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    KillTimer(hwnd, 1);
    if (st.clipped) ClipCursor(nullptr);
    if (st.hidden) ShowCursor(TRUE);
    DestroyWindow(hwnd);
    return 0;
}

#elif defined(__APPLE__)
KeyMapEntry macKeyToWin(std::uint16_t keycode) {
    // macOS HIToolbox virtual keycodes -> {Windows VK, PC Set-1 scancode}
    switch (keycode) {
    case 0: return {0x41, 0x1E};  // A
    case 1: return {0x53, 0x1F};  // S
    case 2: return {0x44, 0x20};  // D
    case 3: return {0x46, 0x21};  // F
    case 4: return {0x48, 0x23};  // H
    case 5: return {0x47, 0x22};  // G
    case 6: return {0x5A, 0x2C};  // Z
    case 7: return {0x58, 0x2D};  // X
    case 8: return {0x43, 0x2E};  // C
    case 9: return {0x56, 0x2F};  // V
    case 11: return {0x42, 0x30}; // B
    case 12: return {0x51, 0x10}; // Q
    case 13: return {0x57, 0x11}; // W
    case 14: return {0x45, 0x12}; // E
    case 15: return {0x52, 0x13}; // R
    case 16: return {0x59, 0x15}; // Y
    case 17: return {0x54, 0x14}; // T
    case 18: return {0x31, 0x02}; // 1
    case 19: return {0x32, 0x03}; // 2
    case 20: return {0x33, 0x04}; // 3
    case 21: return {0x34, 0x05}; // 4
    case 22: return {0x36, 0x07}; // 6
    case 23: return {0x35, 0x06}; // 5
    case 24: return {0xBB, 0x0D}; // =
    case 25: return {0x39, 0x0A}; // 9
    case 26: return {0x37, 0x08}; // 7
    case 27: return {0xBD, 0x0C}; // -
    case 28: return {0x38, 0x09}; // 8
    case 29: return {0x30, 0x0B}; // 0
    case 30: return {0xDD, 0x1B}; // ]
    case 31: return {0x4F, 0x18}; // O
    case 32: return {0x55, 0x16}; // U
    case 33: return {0xDB, 0x1A}; // [
    case 34: return {0x49, 0x17}; // I
    case 35: return {0x50, 0x19}; // P
    case 36: return {0x0D, 0x1C}; // Return
    case 37: return {0x4C, 0x26}; // L
    case 38: return {0x4A, 0x24}; // J
    case 39: return {0xDE, 0x28}; // '
    case 40: return {0x4B, 0x25}; // K
    case 41: return {0xBA, 0x27}; // ;
    case 42: return {0xDC, 0x2B}; // backslash
    case 43: return {0xBC, 0x33}; // ,
    case 44: return {0xBF, 0x35}; // /
    case 45: return {0x4E, 0x31}; // N
    case 46: return {0x4D, 0x32}; // M
    case 47: return {0xBE, 0x34}; // .
    case 48: return {0x09, 0x0F}; // Tab
    case 49: return {0x20, 0x39}; // Space
    case 50: return {0xC0, 0x29}; // `
    case 51: return {0x08, 0x0E}; // Backspace
    case 53: return {0x1B, 0x01}; // Escape
    case 55: return {0x5B, 0xE05B}; // Left Meta
    case 56: return {0xA0, 0x2A};   // Left Shift
    case 57: return {0x14, 0x3A};   // CapsLock
    case 58: return {0xA4, 0x38};   // Left Alt/Option
    case 59: return {0xA2, 0x1D};   // Left Ctrl
    case 60: return {0xA1, 0x36};   // Right Shift
    case 61: return {0xA5, 0xE038}; // Right Alt/Option
    case 62: return {0xA3, 0xE01D}; // Right Ctrl
    case 96: return {0x74, 0x3F};   // F5
    case 97: return {0x75, 0x40};   // F6
    case 98: return {0x76, 0x41};   // F7
    case 99: return {0x72, 0x3D};   // F3
    case 100: return {0x77, 0x42};  // F8
    case 101: return {0x78, 0x43};  // F9
    case 103: return {0x7A, 0x57};  // F11
    case 109: return {0x79, 0x44};  // F10
    case 111: return {0x7B, 0x58};  // F12
    case 115: return {0x24, 0xE047}; // Home
    case 116: return {0x21, 0xE049}; // PageUp
    case 117: return {0x2E, 0xE053}; // Delete
    case 118: return {0x73, 0x3E};   // F4
    case 119: return {0x23, 0xE04F}; // End
    case 120: return {0x71, 0x3C};   // F2
    case 121: return {0x22, 0xE051}; // PageDown
    case 122: return {0x70, 0x3B};   // F1
    case 123: return {0x25, 0xE04B}; // Left
    case 124: return {0x27, 0xE04D}; // Right
    case 125: return {0x28, 0xE050}; // Down
    case 126: return {0x26, 0xE048}; // Up
    default: return {0, 0};
    }
}

int runMacCapture(opennow::lan::Sender& sender) {
    struct State {
        opennow::lan::Sender* sender = nullptr;
        CFRunLoopRef loop = nullptr;
        std::uint8_t modifiers = 0;
        CGEventFlags lastFlags = 0;
    } st{&sender, CFRunLoopGetCurrent(), 0, 0};

    const CGEventMask mask =
        CGEventMaskBit(kCGEventKeyDown) | CGEventMaskBit(kCGEventKeyUp) | CGEventMaskBit(kCGEventFlagsChanged) |
        CGEventMaskBit(kCGEventMouseMoved) | CGEventMaskBit(kCGEventLeftMouseDragged) |
        CGEventMaskBit(kCGEventRightMouseDragged) | CGEventMaskBit(kCGEventOtherMouseDragged) |
        CGEventMaskBit(kCGEventLeftMouseDown) | CGEventMaskBit(kCGEventLeftMouseUp) |
        CGEventMaskBit(kCGEventRightMouseDown) | CGEventMaskBit(kCGEventRightMouseUp) |
        CGEventMaskBit(kCGEventOtherMouseDown) | CGEventMaskBit(kCGEventOtherMouseUp) |
        CGEventMaskBit(kCGEventScrollWheel);

    auto callback = [](CGEventTapProxy, CGEventType type, CGEventRef event, void* ctx) -> CGEventRef {
        auto* s = static_cast<State*>(ctx);
        if (gStop.load(std::memory_order_acquire)) {
            CFRunLoopStop(s->loop);
            return event;
        }
        const CGEventFlags flags = CGEventGetFlags(event);
        std::uint8_t mods = 0;
        if (flags & kCGEventFlagMaskShift) mods |= opennow::modifierShift;
        if (flags & kCGEventFlagMaskControl) mods |= opennow::modifierCtrl;
        if (flags & kCGEventFlagMaskAlternate) mods |= opennow::modifierAlt;
        s->modifiers = mods;

        switch (type) {
        case kCGEventMouseMoved:
        case kCGEventLeftMouseDragged:
        case kCGEventRightMouseDragged:
        case kCGEventOtherMouseDragged: {
            const auto dx = static_cast<std::int16_t>(std::clamp<int64_t>(CGEventGetIntegerValueField(event, kCGMouseEventDeltaX), -32768, 32767));
            const auto dy = static_cast<std::int16_t>(std::clamp<int64_t>(CGEventGetIntegerValueField(event, kCGMouseEventDeltaY), -32768, 32767));
            if (dx || dy) s->sender->sendMouseMove(dx, dy);
            return nullptr;
        }
        case kCGEventLeftMouseDown: s->sender->sendMouseButton(1, true); return nullptr;
        case kCGEventLeftMouseUp: s->sender->sendMouseButton(1, false); return nullptr;
        case kCGEventRightMouseDown: s->sender->sendMouseButton(3, true); return nullptr;
        case kCGEventRightMouseUp: s->sender->sendMouseButton(3, false); return nullptr;
        case kCGEventOtherMouseDown:
        case kCGEventOtherMouseUp: {
            const bool down = type == kCGEventOtherMouseDown;
            const auto btn = CGEventGetIntegerValueField(event, kCGMouseEventButtonNumber);
            const std::uint8_t mapped = btn == 2 ? 2 : btn == 3 ? 4 : btn == 4 ? 5 : 0;
            if (mapped) s->sender->sendMouseButton(mapped, down);
            return nullptr;
        }
        case kCGEventScrollWheel: {
            const auto dy = static_cast<std::int16_t>(std::clamp<int64_t>(CGEventGetIntegerValueField(event, kCGScrollWheelEventDeltaAxis1) * 120, -32768, 32767));
            const auto dx = static_cast<std::int16_t>(std::clamp<int64_t>(CGEventGetIntegerValueField(event, kCGScrollWheelEventDeltaAxis2) * 120, -32768, 32767));
            if (dx || dy) s->sender->sendMouseWheel(dx, dy);
            return nullptr;
        }
        case kCGEventKeyDown:
        case kCGEventKeyUp: {
            const bool down = type == kCGEventKeyDown;
            const auto kc = static_cast<std::uint16_t>(CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode));
            if (down && kc == 53 && (mods & opennow::modifierCtrl) && (mods & opennow::modifierAlt)) {
                CFRunLoopStop(s->loop);
                return nullptr;
            }
            const auto m = macKeyToWin(kc);
            if (m.vk) s->sender->sendKey(m.vk, m.scan, mods, down);
            return nullptr;
        }
        case kCGEventFlagsChanged: {
            const auto kc = static_cast<std::uint16_t>(CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode));
            const auto m = macKeyToWin(kc);
            if (m.vk) {
                bool down = false;
                if (kc == 56 || kc == 60) down = (flags & kCGEventFlagMaskShift) != 0;
                else if (kc == 59 || kc == 62) down = (flags & kCGEventFlagMaskControl) != 0;
                else if (kc == 58 || kc == 61) down = (flags & kCGEventFlagMaskAlternate) != 0;
                else if (kc == 55) down = (flags & kCGEventFlagMaskCommand) != 0;
                else if (kc == 57) down = (flags & kCGEventFlagMaskAlphaShift) != 0;
                s->sender->sendKey(m.vk, m.scan, mods, down);
            }
            s->lastFlags = flags;
            return nullptr;
        }
        default:
            return event;
        }
    };

    CFMachPortRef tap = CGEventTapCreate(kCGHIDEventTap, kCGHeadInsertEventTap, kCGEventTapOptionDefault, mask, callback, &st);
    if (!tap) tap = CGEventTapCreate(kCGSessionEventTap, kCGHeadInsertEventTap, kCGEventTapOptionDefault, mask, callback, &st);
    if (!tap) {
        std::fprintf(stderr, "Could not create macOS event tap. Grant Accessibility permission to your terminal in System Settings > Privacy & Security > Accessibility.\n");
        return 1;
    }
    CFRunLoopSourceRef source = CFMachPortCreateRunLoopSource(kCFAllocatorDefault, tap, 0);
    CFRunLoopAddSource(CFRunLoopGetCurrent(), source, kCFRunLoopCommonModes);
    CGEventTapEnable(tap, true);

    CFRunLoopTimerContext timerCtx{};
    timerCtx.info = &st;
    CFRunLoopTimerRef timer = CFRunLoopTimerCreate(
        kCFAllocatorDefault, CFAbsoluteTimeGetCurrent() + 1.0, 1.0, 0, 0,
        [](CFRunLoopTimerRef, void* info) {
            auto* s = static_cast<State*>(info);
            if (gStop.load(std::memory_order_acquire)) { CFRunLoopStop(s->loop); return; }
            double rtt = 0;
            s->sender->ping(250, rtt);
        },
        &timerCtx);
    CFRunLoopAddTimer(CFRunLoopGetCurrent(), timer, kCFRunLoopCommonModes);

    CGAssociateMouseAndMouseCursorPosition(false);
    CGDisplayHideCursor(kCGDirectMainDisplay);
    std::puts("Capturing mouse & keyboard (macOS CGEventTap). Press Control + Option + Esc to release & quit.");
    CFRunLoopRun();

    CGDisplayShowCursor(kCGDirectMainDisplay);
    CGAssociateMouseAndMouseCursorPosition(true);
    CFRunLoopTimerInvalidate(timer);
    CFRelease(timer);
    CFRunLoopRemoveSource(CFRunLoopGetCurrent(), source, kCFRunLoopCommonModes);
    CFRelease(source);
    CFRelease(tap);
    return 0;
}

#elif defined(__linux__)
KeyMapEntry linuxKeyToWin(std::uint16_t code) {
    // Linux evdev KEY_* -> {Windows VK, PC Set-1 scancode}
    switch (code) {
    case KEY_ESC: return {0x1B, 0x01};
    case KEY_1: return {0x31, 0x02};
    case KEY_2: return {0x32, 0x03};
    case KEY_3: return {0x33, 0x04};
    case KEY_4: return {0x34, 0x05};
    case KEY_5: return {0x35, 0x06};
    case KEY_6: return {0x36, 0x07};
    case KEY_7: return {0x37, 0x08};
    case KEY_8: return {0x38, 0x09};
    case KEY_9: return {0x39, 0x0A};
    case KEY_0: return {0x30, 0x0B};
    case KEY_MINUS: return {0xBD, 0x0C};
    case KEY_EQUAL: return {0xBB, 0x0D};
    case KEY_BACKSPACE: return {0x08, 0x0E};
    case KEY_TAB: return {0x09, 0x0F};
    case KEY_Q: return {0x51, 0x10};
    case KEY_W: return {0x57, 0x11};
    case KEY_E: return {0x45, 0x12};
    case KEY_R: return {0x52, 0x13};
    case KEY_T: return {0x54, 0x14};
    case KEY_Y: return {0x59, 0x15};
    case KEY_U: return {0x55, 0x16};
    case KEY_I: return {0x49, 0x17};
    case KEY_O: return {0x4F, 0x18};
    case KEY_P: return {0x50, 0x19};
    case KEY_LEFTBRACE: return {0xDB, 0x1A};
    case KEY_RIGHTBRACE: return {0xDD, 0x1B};
    case KEY_ENTER: return {0x0D, 0x1C};
    case KEY_LEFTCTRL: return {0xA2, 0x1D};
    case KEY_A: return {0x41, 0x1E};
    case KEY_S: return {0x53, 0x1F};
    case KEY_D: return {0x44, 0x20};
    case KEY_F: return {0x46, 0x21};
    case KEY_G: return {0x47, 0x22};
    case KEY_H: return {0x48, 0x23};
    case KEY_J: return {0x4A, 0x24};
    case KEY_K: return {0x4B, 0x25};
    case KEY_L: return {0x4C, 0x26};
    case KEY_SEMICOLON: return {0xBA, 0x27};
    case KEY_APOSTROPHE: return {0xDE, 0x28};
    case KEY_GRAVE: return {0xC0, 0x29};
    case KEY_LEFTSHIFT: return {0xA0, 0x2A};
    case KEY_BACKSLASH: return {0xDC, 0x2B};
    case KEY_Z: return {0x5A, 0x2C};
    case KEY_X: return {0x58, 0x2D};
    case KEY_C: return {0x43, 0x2E};
    case KEY_V: return {0x56, 0x2F};
    case KEY_B: return {0x42, 0x30};
    case KEY_N: return {0x4E, 0x31};
    case KEY_M: return {0x4D, 0x32};
    case KEY_COMMA: return {0xBC, 0x33};
    case KEY_DOT: return {0xBE, 0x34};
    case KEY_SLASH: return {0xBF, 0x35};
    case KEY_RIGHTSHIFT: return {0xA1, 0x36};
    case KEY_LEFTALT: return {0xA4, 0x38};
    case KEY_SPACE: return {0x20, 0x39};
    case KEY_CAPSLOCK: return {0x14, 0x3A};
    case KEY_F1: return {0x70, 0x3B};
    case KEY_F2: return {0x71, 0x3C};
    case KEY_F3: return {0x72, 0x3D};
    case KEY_F4: return {0x73, 0x3E};
    case KEY_F5: return {0x74, 0x3F};
    case KEY_F6: return {0x75, 0x40};
    case KEY_F7: return {0x76, 0x41};
    case KEY_F8: return {0x77, 0x42};
    case KEY_F9: return {0x78, 0x43};
    case KEY_F10: return {0x79, 0x44};
    case KEY_F11: return {0x7A, 0x57};
    case KEY_F12: return {0x7B, 0x58};
    case KEY_RIGHTCTRL: return {0xA3, 0xE01D};
    case KEY_RIGHTALT: return {0xA5, 0xE038};
    case KEY_HOME: return {0x24, 0xE047};
    case KEY_UP: return {0x26, 0xE048};
    case KEY_PAGEUP: return {0x21, 0xE049};
    case KEY_LEFT: return {0x25, 0xE04B};
    case KEY_RIGHT: return {0x27, 0xE04D};
    case KEY_END: return {0x23, 0xE04F};
    case KEY_DOWN: return {0x28, 0xE050};
    case KEY_PAGEDOWN: return {0x22, 0xE051};
    case KEY_INSERT: return {0x2D, 0xE052};
    case KEY_DELETE: return {0x2E, 0xE053};
    case KEY_LEFTMETA: return {0x5B, 0xE05B};
    default: return {0, 0};
    }
}

bool testBit(const unsigned long* bits, int bit) {
    return (bits[bit / (8 * sizeof(unsigned long))] & (1UL << (bit % (8 * sizeof(unsigned long))))) != 0;
}

int runLinuxCapture(opennow::lan::Sender& sender) {
    std::vector<int> fds;
    DIR* dir = opendir("/dev/input");
    if (dir) {
        while (auto* ent = readdir(dir)) {
            if (std::strncmp(ent->d_name, "event", 5) != 0) continue;
            std::string path = std::string("/dev/input/") + ent->d_name;
            int fd = open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
            if (fd < 0) continue;
            unsigned long evBits[(EV_MAX + 63) / 64]{};
            unsigned long keyBits[(KEY_MAX + 63) / 64]{};
            unsigned long relBits[(REL_MAX + 63) / 64]{};
            ioctl(fd, EVIOCGBIT(0, sizeof(evBits)), evBits);
            ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keyBits)), keyBits);
            ioctl(fd, EVIOCGBIT(EV_REL, sizeof(relBits)), relBits);
            const bool isMouse = testBit(evBits, EV_REL) && testBit(relBits, REL_X) && testBit(relBits, REL_Y);
            const bool isKeyboard = testBit(evBits, EV_KEY) && testBit(keyBits, KEY_A) && testBit(keyBits, KEY_ENTER);
            if (isMouse || isKeyboard) {
                ioctl(fd, EVIOCGRAB, 1);
                fds.push_back(fd);
            } else {
                close(fd);
            }
        }
        closedir(dir);
    }
    if (fds.empty()) {
        std::fprintf(stderr, "No readable /dev/input/event* keyboard or mouse found.\n"
                             "Add your user to the input group (sudo usermod -aG input $USER) or run with sudo.\n");
        return 1;
    }

    std::printf("Capturing %zu input device(s) (Linux evdev). Press Right-Ctrl + Esc to release & quit.\n", fds.size());
    std::vector<pollfd> pfds(fds.size());
    for (std::size_t i = 0; i < fds.size(); ++i) pfds[i] = {fds[i], POLLIN, 0};

    std::uint8_t modifiers = 0;
    bool rightCtrl = false;
    int pendingDx = 0, pendingDy = 0, pendingWheelX = 0, pendingWheelY = 0;
    std::uint64_t nextPing = opennow_clock_us() + 1000000;

    while (!gStop.load(std::memory_order_acquire)) {
        const int ready = poll(pfds.data(), static_cast<nfds_t>(pfds.size()), 100);
        if (ready > 0) {
            for (std::size_t i = 0; i < pfds.size(); ++i) {
                if (!(pfds[i].revents & POLLIN)) continue;
                input_event ev{};
                while (read(pfds[i].fd, &ev, sizeof(ev)) == static_cast<ssize_t>(sizeof(ev))) {
                    if (ev.type == EV_REL) {
                        if (ev.code == REL_X) pendingDx += ev.value;
                        else if (ev.code == REL_Y) pendingDy += ev.value;
                        else if (ev.code == REL_WHEEL) pendingWheelY += ev.value * 120;
                        else if (ev.code == REL_HWHEEL) pendingWheelX += ev.value * 120;
                    } else if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
                        opennow::lan::LanEvent out[2];
                        std::size_t n = 0;
                        if (pendingDx || pendingDy) {
                            out[n++] = {opennow::lan::EventKind::mouseMove, 0, 0, 0,
                                        static_cast<std::uint16_t>(static_cast<std::int16_t>(std::clamp(pendingDx, -32768, 32767))),
                                        static_cast<std::uint16_t>(static_cast<std::int16_t>(std::clamp(pendingDy, -32768, 32767)))};
                            pendingDx = pendingDy = 0;
                        }
                        if (pendingWheelX || pendingWheelY) {
                            out[n++] = {opennow::lan::EventKind::mouseWheel, 0, 0, 0,
                                        static_cast<std::uint16_t>(static_cast<std::int16_t>(std::clamp(pendingWheelX, -32768, 32767))),
                                        static_cast<std::uint16_t>(static_cast<std::int16_t>(std::clamp(pendingWheelY, -32768, 32767)))};
                            pendingWheelX = pendingWheelY = 0;
                        }
                        if (n > 0) sender.sendEvents(out, n);
                    } else if (ev.type == EV_KEY && ev.value != 2) {
                        const bool down = ev.value != 0;
                        if (ev.code == BTN_LEFT) sender.sendMouseButton(1, down);
                        else if (ev.code == BTN_MIDDLE) sender.sendMouseButton(2, down);
                        else if (ev.code == BTN_RIGHT) sender.sendMouseButton(3, down);
                        else if (ev.code == BTN_SIDE) sender.sendMouseButton(4, down);
                        else if (ev.code == BTN_EXTRA) sender.sendMouseButton(5, down);
                        else {
                            if (ev.code == KEY_RIGHTCTRL) rightCtrl = down;
                            if (ev.code == KEY_LEFTSHIFT || ev.code == KEY_RIGHTSHIFT)
                                modifiers = down ? (modifiers | opennow::modifierShift) : (modifiers & ~opennow::modifierShift);
                            if (ev.code == KEY_LEFTCTRL || ev.code == KEY_RIGHTCTRL)
                                modifiers = down ? (modifiers | opennow::modifierCtrl) : (modifiers & ~opennow::modifierCtrl);
                            if (ev.code == KEY_LEFTALT || ev.code == KEY_RIGHTALT)
                                modifiers = down ? (modifiers | opennow::modifierAlt) : (modifiers & ~opennow::modifierAlt);
                            if (down && ev.code == KEY_ESC && rightCtrl) {
                                gStop.store(true, std::memory_order_release);
                                break;
                            }
                            const auto m = linuxKeyToWin(ev.code);
                            if (m.vk) sender.sendKey(m.vk, m.scan, modifiers, down);
                        }
                    }
                }
            }
        }
        const auto now = opennow_clock_us();
        if (now >= nextPing) {
            double rtt = 0;
            sender.ping(250, rtt);
            nextPing = now + 1000000;
        }
    }

    for (int fd : fds) {
        ioctl(fd, EVIOCGRAB, 0);
        close(fd);
    }
    return 0;
}
#endif

} // namespace

int main(int argc, char** argv) {
    std::string host;
    std::uint16_t port = opennow::lan::defaultPort;
    std::string pin;
    std::string name = defaultHostName();
    bool pingOnly = false;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") { printUsage(); return 0; }
        else if (arg == "--ping") pingOnly = true;
        else if (arg == "--host" && i + 1 < argc) host = argv[++i];
        else if (arg == "--port" && i + 1 < argc) port = static_cast<std::uint16_t>(std::atoi(argv[++i]));
        else if (arg == "--pin" && i + 1 < argc) pin = argv[++i];
        else if (arg == "--name" && i + 1 < argc) name = argv[++i];
        else { std::fprintf(stderr, "Unknown argument: %s\n", arg.c_str()); printUsage(); return 2; }
    }

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

    if (host.empty()) {
        std::puts("Searching for XNOW Play on your local network (make sure Network KBM is On)...");
        std::vector<opennow::lan::DiscoveredConsole> found;
        for (int attempt = 0; attempt < 10 && !gStop.load(std::memory_order_acquire); ++attempt) {
            if (opennow::lan::Sender::discover(found, 800, port)) break;
        }
        if (found.empty()) {
            std::fprintf(stderr, "No XNOW Play console found on UDP %u. Check Network KBM is On, or pass --host <xbox-ip>.\n", port);
            return 1;
        }
        const auto& chosen = found.front();
        host = chosen.host;
        port = chosen.port;
        std::printf("Found %s (%s:%u)\n", chosen.name.c_str(), host.c_str(), port);
    }

    if (pin.empty()) {
        std::printf("Enter 4-digit PIN shown on Xbox: ");
        std::fflush(stdout);
        if (!std::getline(std::cin, pin)) return 1;
        while (!pin.empty() && (pin.back() == '\r' || pin.back() == '\n' || pin.back() == ' ')) pin.pop_back();
    }

    opennow::lan::Sender sender;
    std::string error;
    if (!sender.connect(host, port, pin, name, 2000, &error)) {
        std::fprintf(stderr, "Pairing failed: %s\n", error.c_str());
        return 1;
    }

    double rttMs = 0;
    if (sender.ping(500, rttMs)) {
        std::printf("Connected! Encrypted LAN delay: %.2f ms\n", rttMs);
    } else {
        std::puts("Connected!");
    }

    if (pingOnly) {
        double minMs = 1e9, maxMs = 0, sumMs = 0;
        unsigned ok = 0;
        for (int i = 0; i < 5; ++i) {
            double ms = 0;
            if (sender.ping(500, ms)) {
                minMs = std::min(minMs, ms);
                maxMs = std::max(maxMs, ms);
                sumMs += ms;
                ++ok;
                std::printf("  ping %d: %.2f ms\n", i + 1, ms);
            }
        }
        if (ok) std::printf("LAN RTT min/avg/max: %.2f / %.2f / %.2f ms\n", minMs, sumMs / ok, maxMs);
        sender.disconnect();
        return ok ? 0 : 1;
    }

    int rc = 0;
#ifdef _WIN32
    rc = runWindowsCapture(sender);
#elif defined(__APPLE__)
    rc = runMacCapture(sender);
#elif defined(__linux__)
    rc = runLinuxCapture(sender);
#else
    std::fprintf(stderr, "Raw input capture is not implemented for this platform.\n");
    rc = 1;
#endif
    sender.disconnect();
    std::puts("Disconnected cleanly.");
    return rc;
}
