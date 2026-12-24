// SPDX-License-Identifier: GPL-3.0-or-later
// Media pipeline shared by every front end: compressed queue, loss recovery, decode thread and Opus
// receiver. Queue and recovery policy follow OpenNOW-PS5's Media; decoding and output are sinks.
#pragma once
#include "audio_receiver.hpp"
#include "compressed_queue.hpp"
#include "stream_settings.hpp"
#include "video_recovery.hpp"
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <thread>
namespace opennow {
struct DecodeResult { bool ok=false; unsigned pictures=0; int width=0,height=0,error=0; };
class VideoSink {
public:
    virtual ~VideoSink()=default;
    virtual bool open(const StreamSettings&)=0;           // stream thread, before the first unit
    // Decode thread. One Annex B access unit; data has CompressedQueue padding after size.
    virtual DecodeResult decode(const std::uint8_t* data,std::size_t size)=0;
    virtual void flush()=0;                               // decode thread: forget reference pictures
    virtual void close()=0;                               // stream thread, after the decode thread ended
};
class AudioSink {
public:
    virtual ~AudioSink()=default;
    // Starts calling receiver.pop() for 256-frame 48 kHz stereo blocks until stop() returns.
    virtual bool start(audio::Receiver& receiver)=0;
    virtual void stop()=0;
};
class Media {
public:
    Media(VideoSink& video,AudioSink& audio) noexcept:videoSink_(video),audioSink_(audio){}
    ~Media(){stop();}
    Media(const Media&)=delete;
    Media& operator=(const Media&)=delete;
    bool start(const StreamSettings&,unsigned audioChannels) noexcept;
    void stop() noexcept;
    bool configureAudio(const audio::Format&) noexcept;
    unsigned audioCapacity() const noexcept {return 2;}
    void requireKeyframe() noexcept;
    bool video(const std::uint8_t*,std::size_t) noexcept;
    void audio(const std::uint8_t*,std::size_t,std::uint16_t sequence,std::uint8_t payload,std::uint32_t timestamp) noexcept;
    // frames: decoded. presented: shown, counted by the front end (or equal to frames without a display).
    std::atomic_uint frames{0},presented{0},videoBytes{0},idrFrames{0},queueDrops{0},corruptFrames{0},recoveryResets{0};
    std::atomic_int decodedWidth{0},decodedHeight{0},decodeError{0};
    std::atomic_bool actualHdr{false};
    std::atomic_uint queueUs{0},decodeUs{0},renderUs{0};  // latest frame pipeline latency stages
    std::atomic_uint audioPackets{0},audioErrors{0},audioRecovered{0},audioConcealed{0},audioUnderruns{0},
        audioChannels{0},audioBytes{0},audioSamples{0},audioQueueFrames{0},audioDroppedFrames{0},
        audioFecAttempts{0},audioStereoFallbacks{0};
    unsigned queueDepth(){std::lock_guard guard(lock_);return static_cast<unsigned>(compressed_.size());}
private:
    void decodeLoop() noexcept;
    void updateAudioStats() noexcept;
    VideoSink& videoSink_;AudioSink& audioSink_;
    StreamSettings settings_{};
    video::CompressedQueue compressed_;video::Recovery recovery_;
    audio::Receiver audioReceiver_;
    std::mutex lock_;std::condition_variable wake_;std::thread thread_;
    std::atomic_bool running_{false};
    bool videoOpen_=false,audioOpen_=false;
};
}
