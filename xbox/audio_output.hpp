// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "stream/media.hpp"
#include <array>
#include <atomic>
#include <cstdint>
#include <winrt/base.h>
#include <xaudio2.h>
// 48 kHz stereo through XAudio2, three 5.3 ms blocks deep (~16 ms hardware queue).
class AudioOutput final:public opennow::AudioSink,private IXAudio2VoiceCallback {
public:
    ~AudioOutput() {stop();}
    bool start(opennow::audio::Receiver&) override;
    void stop() override;
private:
    static constexpr unsigned blocks=3,frames=256;
    void submit(unsigned) noexcept;
    void STDMETHODCALLTYPE OnBufferEnd(void* context) noexcept override;
    void STDMETHODCALLTYPE OnVoiceProcessingPassStart(UINT32) noexcept override {}
    void STDMETHODCALLTYPE OnVoiceProcessingPassEnd() noexcept override {}
    void STDMETHODCALLTYPE OnStreamEnd() noexcept override {}
    void STDMETHODCALLTYPE OnBufferStart(void*) noexcept override {}
    void STDMETHODCALLTYPE OnLoopEnd(void*) noexcept override {}
    void STDMETHODCALLTYPE OnVoiceError(void*,HRESULT) noexcept override {}
    winrt::com_ptr<IXAudio2> engine_;
    IXAudio2MasteringVoice* master_=nullptr;IXAudio2SourceVoice* voice_=nullptr;
    opennow::audio::Receiver* receiver_=nullptr;std::atomic_bool running_{false};
    std::array<std::array<std::int16_t,frames*2>,blocks> pcm_{};
};
