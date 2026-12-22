// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "stream/media.hpp"
#include <d3d11_4.h>
#include <mutex>
#include <winrt/base.h>
struct AVBufferRef;struct AVCodecContext;struct AVFrame;struct AVPacket;
// H.264 / HEVC through FFmpeg's D3D11VA path, the one Moonlight ships on Xbox. Pictures stay on the GPU.
class VideoDecoder final:public opennow::VideoSink {
public:
    explicit VideoDecoder(winrt::com_ptr<ID3D11Device> device):device_(std::move(device)){}
    ~VideoDecoder() override {close();}
    bool open(const opennow::StreamSettings&) override;
    opennow::DecodeResult decode(const std::uint8_t*,std::size_t) override;
    void flush() override;
    void close() override;
    // Render thread. The newest picture not yet taken, or null. Free it with av_frame_free.
    AVFrame* take() noexcept;
private:
    void publish(AVFrame*) noexcept;
    winrt::com_ptr<ID3D11Device> device_;
    AVCodecContext* codec_=nullptr;AVPacket* packet_=nullptr;
    std::mutex lock_;AVFrame* latest_=nullptr;
};
