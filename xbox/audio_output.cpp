// SPDX-License-Identifier: GPL-3.0-or-later
#include "audio_output.hpp"
#include "platform.h"
#include <cstdio>
bool AudioOutput::start(opennow::audio::Receiver& receiver) {
    stop();
    WAVEFORMATEX format{};
    format.wFormatTag=WAVE_FORMAT_PCM;format.nChannels=2;format.nSamplesPerSec=48000;format.wBitsPerSample=16;
    format.nBlockAlign=4;format.nAvgBytesPerSec=48000*4;
    HRESULT hr=XAudio2Create(engine_.put(),0,XAUDIO2_DEFAULT_PROCESSOR);
    if(SUCCEEDED(hr))hr=engine_->CreateMasteringVoice(&master_,2,48000);
    if(SUCCEEDED(hr))hr=engine_->CreateSourceVoice(&voice_,&format,XAUDIO2_VOICE_NOPITCH,1.0f,this);
    if(SUCCEEDED(hr)) {
        receiver_=&receiver;running_.store(true,std::memory_order_release);
        for(unsigned i=0;i<blocks;++i)submit(i);
        hr=voice_->Start();
    }
    if(FAILED(hr)){char note[64];std::snprintf(note,sizeof(note),"AUDIO XAudio2 failed hr=0x%08lx",static_cast<unsigned long>(hr));opennow_media_note(note);stop();return false;}
    return true;
}
void AudioOutput::submit(unsigned index) noexcept {
    if(!running_.load(std::memory_order_acquire)||!voice_||!receiver_)return;
    receiver_->pop(pcm_[index].data());
    XAUDIO2_BUFFER buffer{};
    buffer.AudioBytes=sizeof(pcm_[index]);buffer.pAudioData=reinterpret_cast<const BYTE*>(pcm_[index].data());
    buffer.pContext=reinterpret_cast<void*>(static_cast<std::uintptr_t>(index));
    (void)voice_->SubmitSourceBuffer(&buffer);
}
void AudioOutput::OnBufferEnd(void* context) noexcept {
    if(running_.load(std::memory_order_acquire))submit(static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(context)));
}
void AudioOutput::stop() {
    running_.store(false,std::memory_order_release);
    if(voice_){voice_->Stop();voice_->DestroyVoice();voice_=nullptr;} // waits for a running callback
    if(master_){master_->DestroyVoice();master_=nullptr;}
    engine_=nullptr;receiver_=nullptr;
}
