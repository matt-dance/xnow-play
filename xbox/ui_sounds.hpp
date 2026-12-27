// SPDX-License-Identifier: GPL-3.0-or-later
// Lightweight polyphonic XAudio2 player for soft UI/UX cues (48 kHz 16-bit stereo WAV).
#pragma once
#include "ui_state.hpp"
#include <array>
#include <cstdint>
#include <vector>
#include <winrt/base.h>
#include <xaudio2.h>
class UiSounds {
public:
    UiSounds()=default;
    ~UiSounds() {shutdown();}
    UiSounds(const UiSounds&)=delete;
    UiSounds& operator=(const UiSounds&)=delete;
    void init();
    void play(UiSound) noexcept;
    void suspend() noexcept;
    void resume() noexcept;
    void shutdown() noexcept;
private:
    static constexpr unsigned voiceCount=6;
    static constexpr unsigned cueCount=static_cast<unsigned>(UiSound::errorSoft)+1;
    winrt::com_ptr<IXAudio2> engine_;
    IXAudio2MasteringVoice* master_=nullptr;
    std::array<IXAudio2SourceVoice*,voiceCount> voices_{};
    std::array<std::vector<std::uint8_t>,cueCount> clips_{};
    unsigned nextVoice_=0;
    bool ready_=false;
};
