// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "stream/media.hpp"
#include <atomic>
#include <cstdint>
#include <d3d11_4.h>
#include <mutex>
#include <winrt/base.h>
struct AVBufferRef;struct AVCodecContext;struct AVFrame;struct AVPacket;
// H.264 / HEVC through FFmpeg's D3D11VA path, the one Moonlight ships on Xbox. Pictures stay on the GPU.
class VideoDecoder final:public opennow::VideoSink {
public:
    struct ReadyFrame { AVFrame* frame=nullptr; std::uint64_t decodedAtUs=0; };
    explicit VideoDecoder(winrt::com_ptr<ID3D11Device> device);
    ~VideoDecoder() override;
    bool open(const opennow::StreamSettings&) override;
    opennow::DecodeResult decode(const std::uint8_t*,std::size_t) override;
    void flush() override;
    void close() override;
    // Render thread. The newest picture not yet taken (and when decoding finished), or null. Free frame with av_frame_free.
    ReadyFrame take() noexcept;
    // Render thread. Lock-free check whether a fresh decoded picture is ready for take().
    bool hasFrame() const noexcept {return hasFrame_.load(std::memory_order_acquire);}
    // Render thread. Blocks up to timeoutMs until publish() delivers a fresh picture.
    bool waitForFrame(unsigned timeoutMs) const noexcept;
private:
    void publish(AVFrame*) noexcept;
    winrt::com_ptr<ID3D11Device> device_;
    AVCodecContext* codec_=nullptr;AVPacket* packet_=nullptr;AVFrame* scratch_=nullptr;
    HANDLE readyEvent_=nullptr;
    std::mutex lock_;AVFrame* latest_=nullptr;std::uint64_t latestAtUs_=0;
    std::atomic_bool hasFrame_{false};
};
