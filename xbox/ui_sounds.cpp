// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui_sounds.hpp"
#include "platform.h"
#include <cstdio>
#include <cstring>
#include <fstream>
namespace {
std::uint32_t readU32(const std::uint8_t* p) noexcept {
    return static_cast<std::uint32_t>(p[0])|(static_cast<std::uint32_t>(p[1])<<8)|
           (static_cast<std::uint32_t>(p[2])<<16)|(static_cast<std::uint32_t>(p[3])<<24);
}
bool loadWavPcm(const char* path,std::vector<std::uint8_t>& out) {
    std::ifstream file(path,std::ios::binary|std::ios::ate);
    if(!file)return false;
    const auto size=file.tellg();
    if(size<44||size>2*1024*1024)return false;
    std::vector<std::uint8_t> raw(static_cast<std::size_t>(size));
    file.seekg(0);
    if(!file.read(reinterpret_cast<char*>(raw.data()),size))return false;
    if(std::memcmp(raw.data(),"RIFF",4)!=0||std::memcmp(raw.data()+8,"WAVE",4)!=0)return false;
    std::size_t at=12;
    while(at+8<=raw.size()) {
        const std::uint32_t chunkSize=readU32(raw.data()+at+4);
        if(at+8+chunkSize>raw.size())break;
        if(std::memcmp(raw.data()+at,"data",4)==0) {
            out.assign(raw.begin()+static_cast<std::ptrdiff_t>(at+8),raw.begin()+static_cast<std::ptrdiff_t>(at+8+chunkSize));
            return !out.empty();
        }
        at+=8+chunkSize+(chunkSize&1u);
    }
    return false;
}
}
void UiSounds::init() {
    shutdown();
    static constexpr const char* files[cueCount]={
        nullptr,
        "Assets/Sounds/focus_move.wav",
        "Assets/Sounds/tab_switch.wav",
        "Assets/Sounds/select.wav",
        "Assets/Sounds/back.wav",
        "Assets/Sounds/toggle.wav",
        "Assets/Sounds/quick_menu.wav",
        "Assets/Sounds/launch_game.wav",
        "Assets/Sounds/error_soft.wav"
    };
    unsigned loaded=0;
    for(unsigned i=1;i<cueCount;++i) {
        if(files[i]&&loadWavPcm(opennow_app_file(files[i]),clips_[i]))++loaded;
    }
    if(!loaded)return;
    WAVEFORMATEX format{};
    format.wFormatTag=WAVE_FORMAT_PCM;format.nChannels=2;format.nSamplesPerSec=48000;format.wBitsPerSample=16;
    format.nBlockAlign=4;format.nAvgBytesPerSec=48000*4;
    HRESULT hr=XAudio2Create(engine_.put(),0,XAUDIO2_DEFAULT_PROCESSOR);
    if(SUCCEEDED(hr))hr=engine_->CreateMasteringVoice(&master_,2,48000);
    if(SUCCEEDED(hr)) {
        for(unsigned i=0;i<voiceCount;++i) {
            hr=engine_->CreateSourceVoice(&voices_[i],&format,XAUDIO2_VOICE_NOPITCH,1.0f);
            if(FAILED(hr))break;
        }
    }
    if(FAILED(hr)) {
        char note[64];std::snprintf(note,sizeof(note),"UI-AUDIO XAudio2 init failed hr=0x%08lx",static_cast<unsigned long>(hr));
        opennow_media_note(note);
        shutdown();return;
    }
    ready_=true;
}
void UiSounds::play(UiSound sound) noexcept {
    if(!ready_)return;
    const auto idx=static_cast<unsigned>(sound);
    if(!idx||idx>=cueCount||clips_[idx].empty())return;
    IXAudio2SourceVoice* target=nullptr;
    for(unsigned i=0;i<voiceCount;++i) {
        auto* v=voices_[(nextVoice_+i)%voiceCount];
        if(!v)continue;
        XAUDIO2_VOICE_STATE state{};v->GetState(&state,XAUDIO2_VOICE_NOSAMPLESPLAYED);
        if(state.BuffersQueued==0){target=v;nextVoice_=(nextVoice_+i+1)%voiceCount;break;}
    }
    if(!target){target=voices_[nextVoice_%voiceCount];nextVoice_=(nextVoice_+1)%voiceCount;}
    if(!target)return;
    (void)target->Stop(0);
    (void)target->FlushSourceBuffers();
    XAUDIO2_BUFFER buffer{};
    buffer.Flags=XAUDIO2_END_OF_STREAM;
    buffer.AudioBytes=static_cast<UINT32>(clips_[idx].size());
    buffer.pAudioData=clips_[idx].data();
    if(SUCCEEDED(target->SubmitSourceBuffer(&buffer)))(void)target->Start(0);
}
void UiSounds::suspend() noexcept {
    if(!ready_||!engine_)return;
    for(auto* v:voices_)if(v){(void)v->Stop(0);(void)v->FlushSourceBuffers();}
    engine_->StopEngine();
}
void UiSounds::resume() noexcept {
    if(!ready_||!engine_)return;
    (void)engine_->StartEngine();
}
void UiSounds::shutdown() noexcept {
    ready_=false;
    for(auto& v:voices_)if(v){(void)v->Stop(0);v->DestroyVoice();v=nullptr;}
    if(master_){master_->DestroyVoice();master_=nullptr;}
    engine_=nullptr;
    for(auto& c:clips_)c.clear();
}
