// SPDX-License-Identifier: GPL-3.0-or-later
// Frame pool setup follows moonlight-xbox's FFmpegDecoder (GPL-3.0).
#include "video_decoder.hpp"
#include "platform.h"
#include <cstdarg>
#include <cstdio>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/log.h>
}
namespace {
void log(void*,int level,const char* format,va_list args) {
    if(level>AV_LOG_ERROR)return;
    static std::atomic_uint lines{0};if(++lines>200)return;
    char text[256],note[288];std::vsnprintf(text,sizeof(text),format,args);
    for(char* c=text;*c;++c)if(*c=='\n')*c=0;
    std::snprintf(note,sizeof(note),"FFMPEG %s",text);opennow_media_note(note);
}
void note(const char* what,int error) {char text[160];std::snprintf(text,sizeof(text),"DECODER %s error=%d",what,error);opennow_media_note(text);}
// The decoder's surfaces must also be shader resources, so the renderer can sample them without a copy.
AVPixelFormat chooseFormat(AVCodecContext* codec,const AVPixelFormat* offered) {
    for(;*offered!=AV_PIX_FMT_NONE;++offered) {
        if(*offered!=AV_PIX_FMT_D3D11)continue;
        AVBufferRef* pool=nullptr;
        int error=avcodec_get_hw_frames_parameters(codec,codec->hw_device_ctx,AV_PIX_FMT_D3D11,&pool);
        if(error>=0) {
            auto* frames=reinterpret_cast<AVHWFramesContext*>(pool->data);
            frames->initial_pool_size+=4; // one waiting, one on screen, and slack for the GPU
            reinterpret_cast<AVD3D11VAFramesContext*>(frames->hwctx)->BindFlags|=D3D11_BIND_SHADER_RESOURCE;
            error=av_hwframe_ctx_init(pool);
        }
        if(error<0){note("surface pool",error);av_buffer_unref(&pool);break;}
        av_buffer_unref(&codec->hw_frames_ctx);codec->hw_frames_ctx=pool;
        return AV_PIX_FMT_D3D11;
    }
    note("no hardware format offered",0);return AV_PIX_FMT_NONE;
}
}
VideoDecoder::VideoDecoder(winrt::com_ptr<ID3D11Device> device)
    : device_(std::move(device)),
      readyEvent_(CreateEventExW(nullptr,nullptr,0,EVENT_MODIFY_STATE|SYNCHRONIZE)) {}
VideoDecoder::~VideoDecoder() {
    close();
    if(readyEvent_){CloseHandle(readyEvent_);readyEvent_=nullptr;}
}
bool VideoDecoder::open(const opennow::StreamSettings& settings) {
    close();av_log_set_callback(log);
    const auto* decoder=avcodec_find_decoder(settings.codec()==opennow::VideoCodec::hevc?AV_CODEC_ID_HEVC:AV_CODEC_ID_H264);
    codec_=decoder?avcodec_alloc_context3(decoder):nullptr;packet_=av_packet_alloc();scratch_=av_frame_alloc();
    AVBufferRef* hardware=av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
    if(!codec_||!packet_||!scratch_||!hardware){note("not available",0);av_buffer_unref(&hardware);close();return false;}
    auto* d3d=static_cast<AVD3D11VADeviceContext*>(reinterpret_cast<AVHWDeviceContext*>(hardware->data)->hwctx);
    d3d->device=device_.get();d3d->device->AddRef(); // FFmpeg releases it
    int error=av_hwdevice_ctx_init(hardware);
    if(error<0){note("D3D11 video device",error);av_buffer_unref(&hardware);close();return false;}
    codec_->hw_device_ctx=hardware;codec_->get_format=chooseFormat;codec_->flags|=AV_CODEC_FLAG_LOW_DELAY;codec_->thread_count=1;
    error=avcodec_open2(codec_,decoder,nullptr);
    if(error<0){note("open",error);close();return false;}
    return true;
}
opennow::DecodeResult VideoDecoder::decode(const std::uint8_t* data,std::size_t size) {
    if(!codec_||!packet_||!scratch_)return {false,0,0,0,AVERROR(EINVAL)};
    packet_->data=const_cast<std::uint8_t*>(data);packet_->size=static_cast<int>(size);
    int error=avcodec_send_packet(codec_,packet_);
    packet_->data=nullptr;packet_->size=0;
    if(error<0)return {false,0,0,0,error};
    opennow::DecodeResult result{true,0,0,0,0};
    for(;;) {
        error=avcodec_receive_frame(codec_,scratch_);
        if(error==AVERROR(EAGAIN)||error==AVERROR_EOF)return result;
        if(error<0||scratch_->format!=AV_PIX_FMT_D3D11||scratch_->decode_error_flags||(scratch_->flags&AV_FRAME_FLAG_CORRUPT)) {
            const int reason=error<0?error:scratch_->decode_error_flags?scratch_->decode_error_flags:-1;
            av_frame_unref(scratch_);return {false,0,0,0,reason};
        }
        AVFrame* frame=av_frame_alloc();
        if(!frame){av_frame_unref(scratch_);return {false,0,0,0,AVERROR(ENOMEM)};}
        av_frame_move_ref(frame,scratch_);
        ++result.pictures;result.width=frame->width;result.height=frame->height;publish(frame);
    }
}
void VideoDecoder::flush() {if(codec_)avcodec_flush_buffers(codec_);}
void VideoDecoder::publish(AVFrame* frame) noexcept {
    const bool hasFrame=frame!=nullptr;
    const auto now=hasFrame?opennow_clock_us():0;
    {std::lock_guard g(lock_);std::swap(latest_,frame);latestAtUs_=now;hasFrame_.store(hasFrame,std::memory_order_release);}
    if(hasFrame&&readyEvent_)SetEvent(readyEvent_);
    av_frame_free(&frame); // a picture the display never got to
}
VideoDecoder::ReadyFrame VideoDecoder::take() noexcept {
    std::lock_guard g(lock_);
    hasFrame_.store(false,std::memory_order_release);
    return {std::exchange(latest_,nullptr),std::exchange(latestAtUs_,0)};
}
bool VideoDecoder::waitForFrame(unsigned timeoutMs) const noexcept {
    if(!readyEvent_)return false;
    return WaitForSingleObjectEx(readyEvent_,timeoutMs,FALSE)==WAIT_OBJECT_0;
}
void VideoDecoder::close() {publish(nullptr);av_frame_free(&scratch_);avcodec_free_context(&codec_);av_packet_free(&packet_);}
