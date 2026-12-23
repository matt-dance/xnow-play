// SPDX-License-Identifier: GPL-3.0-or-later
#include "media.hpp"
#include "../platform.h"
#include <cstdio>
namespace opennow {
namespace {
constexpr unsigned queueUnits=8;
constexpr std::size_t unitLimit=4*1024*1024,unitPadding=64; // FFmpeg's AV_INPUT_BUFFER_PADDING_SIZE
}
bool Media::start(const StreamSettings& settings,unsigned channels) noexcept try {
    stop();
    if(validateSettings(settings)!=SettingsError::none||channels!=2)return false;
    settings_=settings;recovery_.reset();
    for(auto* n:{&frames,&presented,&videoBytes,&idrFrames,&queueDrops,&corruptFrames,&recoveryResets,&queueUs,&decodeUs,&renderUs})*n=0;
    decodedWidth=decodedHeight=decodeError=0;actualHdr=false;
    if(!compressed_.open(queueUnits,unitLimit,unitPadding)||!audioReceiver_.open(channels)){stop();return false;}
    videoOpen_=true;
    if(!videoSink_.open(settings_)){opennow_media_note("MEDIA video decoder failed to open");stop();return false;}
    audioOpen_=true;
    if(!audioSink_.start(audioReceiver_)){opennow_media_note("MEDIA audio output failed to open");stop();return false;}
    running_=true;thread_=std::thread([this]{decodeLoop();});
    return true;
} catch(...) {stop();return false;}
void Media::stop() noexcept {
    {std::lock_guard lock(lock_);running_=false;}
    wake_.notify_all();
    if(thread_.joinable())thread_.join();
    if(audioOpen_){audioSink_.stop();audioOpen_=false;}
    audioReceiver_.close();
    if(videoOpen_){videoSink_.close();videoOpen_=false;}
    compressed_.close();
}
bool Media::configureAudio(const audio::Format& format) noexcept {
    if(!running_||!audioReceiver_.configure(format))return false;
    updateAudioStats();return true;
}
void Media::requireKeyframe() noexcept {
    std::lock_guard lock(lock_);recovery_.invalidate();compressed_.clear();++recoveryResets;
}
bool Media::video(const std::uint8_t* data,std::size_t size) noexcept {
    videoBytes+=static_cast<unsigned>(size);
    if(!running_||!data||!size||size>unitLimit)return false;
    const bool hevc=settings_.codec()==VideoCodec::hevc,keyframe=video::Recovery::hasIdr(data,size,hevc);
    bool queued;
    {
        std::lock_guard lock(lock_);
        if(compressed_.full()) {
            const auto discarded=compressed_.discardBeforeKeyframe(keyframe);
            if(discarded)queueDrops+=discarded;
            else {recovery_.invalidate();compressed_.clear();++queueDrops;++recoveryResets;}
        }
        if(!recovery_.accept(data,size,hevc))return false; // the caller asks NVIDIA for a keyframe
        queued=compressed_.push(data,size,opennow_clock_us(),keyframe);
    }
    if(queued)wake_.notify_one();
    return queued;
}
void Media::decodeLoop() noexcept {
    opennow_raise_thread_priority(1);
    std::uint64_t decoderEpoch=UINT64_MAX;const bool hevc=settings_.codec()==VideoCodec::hevc;
    for(;;) {
        video::CompressedQueue::Unit unit;std::uint64_t epoch;
        {
            std::unique_lock lock(lock_);
            wake_.wait(lock,[this]{return !running_||compressed_.size();});
            if(!running_)return;
            unit=compressed_.take();epoch=recovery_.epoch();
        }
        // take() keeps the bytes ours until the next take(), so decoding runs without the lock.
        if(epoch!=decoderEpoch){videoSink_.flush();decoderEpoch=epoch;}
        if(video::Recovery::hasIdr(unit.data,unit.size,hevc))++idrFrames;
        const auto began=opennow_clock_us();
        if(began>=unit.received)queueUs=static_cast<unsigned>(began-unit.received);
        const auto result=videoSink_.decode(unit.data,unit.size);
        decodeUs=static_cast<unsigned>(opennow_clock_us()-began);
        if(!result.ok) {
            decodeError=result.error;++corruptFrames;
            char note[96];std::snprintf(note,sizeof(note),"VIDEO decode failed error=%d; waiting for a keyframe",result.error);opennow_media_note(note);
            requireKeyframe();continue;
        }
        if(result.pictures) {
            if(!frames) {char note[96];std::snprintf(note,sizeof(note),"VIDEO first picture %dx%d",result.width,result.height);opennow_media_note(note);}
            decodedWidth=result.width;decodedHeight=result.height;decodeError=0;frames+=result.pictures;
        }
    }
}
void Media::audio(const std::uint8_t* data,std::size_t size,std::uint16_t sequence,std::uint8_t payload,std::uint32_t timestamp) noexcept {
    if(!running_)return;
    audioReceiver_.receive(data,size,sequence,payload,timestamp);updateAudioStats();
}
void Media::updateAudioStats() noexcept {
    const auto s=audioReceiver_.stats();
    audioPackets=s.packets;audioErrors=s.errors;audioRecovered=s.recovered;audioConcealed=s.concealed;audioUnderruns=s.underruns;
    audioChannels=s.channels;audioBytes=s.bytes;audioSamples=s.samples;audioQueueFrames=s.queueFrames;
    audioDroppedFrames=s.droppedFrames;audioFecAttempts=s.fecAttempts;audioStereoFallbacks=s.stereoFallbacks;
}
}
