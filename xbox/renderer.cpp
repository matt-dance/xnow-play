// SPDX-License-Identifier: GPL-3.0-or-later
#include "renderer.hpp"
#include "platform.h"
#include "diagnostics.hpp"
#include "overlay_ps.h"
#include "overlay_vs.h"
#include "video_decoder.hpp"
#include "video_ps.h"
#include "video_vs.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>
extern "C" {
#include <libavutil/frame.h>
#include <libavutil/mastering_display_metadata.h>
}
using winrt::check_hresult;using winrt::com_ptr;
namespace {
struct Constants {float r[4],g[4],b[4],uvScale[2],chromaMax[2];};
static_assert(sizeof(Constants)==64);
Constants conversion(const AVFrame& frame,const D3D11_TEXTURE2D_DESC& surface) {
    const bool bt2020=frame.colorspace==AVCOL_SPC_BT2020_NCL||frame.colorspace==AVCOL_SPC_BT2020_CL;
    const bool sd=!bt2020&&(frame.colorspace==AVCOL_SPC_BT470BG||frame.colorspace==AVCOL_SPC_SMPTE170M),full=frame.color_range==AVCOL_RANGE_JPEG;
    const float kr=bt2020?0.2627f:sd?0.299f:0.2126f,kb=bt2020?0.0593f:sd?0.114f:0.0722f,kg=1-kr-kb;
    // P010 keeps 10-bit samples in the high bits of 16, so its code points sit at n*64/65535, not n/255.
    const bool ten=surface.Format==DXGI_FORMAT_P010;const float unit=ten?64.f/65535:1.f/255,scale=ten?4.f:1.f,top=ten?1023.f:255.f;
    const float y=1/(unit*(full?top:219*scale)),c=1/(unit*(full?top:224*scale)),y0=full?0.f:16*scale*unit,c0=128*scale*unit;
    const float rv=2*(1-kr)*c,bu=2*(1-kb)*c,gu=-2*(1-kb)*kb/kg*c,gv=-2*(1-kr)*kr/kg*c;
    Constants k{{y,0,rv,-y*y0-rv*c0},{y,gu,gv,-y*y0-(gu+gv)*c0},{y,bu,0,-y*y0-bu*c0},{},{}};
    k.uvScale[0]=static_cast<float>(frame.width)/surface.Width;k.uvScale[1]=static_cast<float>(frame.height)/surface.Height;
    k.chromaMax[0]=k.uvScale[0]-1.f/surface.Width;k.chromaMax[1]=k.uvScale[1]-1.f/surface.Height;
    return k;
}
bool isHdr10Frame(const AVFrame& frame,const D3D11_TEXTURE2D_DESC& surface) noexcept {
    if(frame.color_trc==AVCOL_TRC_SMPTE2084)return true;
    return surface.Format==DXGI_FORMAT_P010&&frame.color_trc==AVCOL_TRC_UNSPECIFIED&&
        frame.color_primaries==AVCOL_PRI_BT2020&&(frame.colorspace==AVCOL_SPC_BT2020_NCL||frame.colorspace==AVCOL_SPC_BT2020_CL);
}
UINT16 chromaCoord(AVRational v,UINT16 fallback) noexcept {
    if(v.den<=0||v.num<=0)return fallback;
    const double scaled=static_cast<double>(v.num)/v.den*50000.0;
    return static_cast<UINT16>(std::clamp(scaled+0.5,0.0,65535.0));
}
DXGI_HDR_METADATA_HDR10 hdrMetadataFor(const AVFrame* frame) noexcept {
    // Standard BT.2020 / D65 / 1000-nit defaults when the stream omits static SEI metadata.
    DXGI_HDR_METADATA_HDR10 m{};
    m.RedPrimary[0]=35400;m.RedPrimary[1]=14600;
    m.GreenPrimary[0]=8500;m.GreenPrimary[1]=39850;
    m.BluePrimary[0]=6550;m.BluePrimary[1]=2300;
    m.WhitePoint[0]=15635;m.WhitePoint[1]=16450;
    m.MaxMasteringLuminance=1000;m.MinMasteringLuminance=50;
    m.MaxContentLightLevel=1000;m.MaxFrameAverageLightLevel=400;
    if(!frame)return m;
    if(const auto* sd=av_frame_get_side_data(frame,AV_FRAME_DATA_MASTERING_DISPLAY_METADATA);sd&&sd->size>=sizeof(AVMasteringDisplayMetadata)) {
        const auto* md=reinterpret_cast<const AVMasteringDisplayMetadata*>(sd->data);
        if(md->has_primaries) {
            m.RedPrimary[0]=chromaCoord(md->display_primaries[0][0],m.RedPrimary[0]);
            m.RedPrimary[1]=chromaCoord(md->display_primaries[0][1],m.RedPrimary[1]);
            m.GreenPrimary[0]=chromaCoord(md->display_primaries[1][0],m.GreenPrimary[0]);
            m.GreenPrimary[1]=chromaCoord(md->display_primaries[1][1],m.GreenPrimary[1]);
            m.BluePrimary[0]=chromaCoord(md->display_primaries[2][0],m.BluePrimary[0]);
            m.BluePrimary[1]=chromaCoord(md->display_primaries[2][1],m.BluePrimary[1]);
            m.WhitePoint[0]=chromaCoord(md->white_point[0],m.WhitePoint[0]);
            m.WhitePoint[1]=chromaCoord(md->white_point[1],m.WhitePoint[1]);
        }
        if(md->has_luminance) {
            if(md->max_luminance.den>0&&md->max_luminance.num>0)
                m.MaxMasteringLuminance=static_cast<UINT>(std::clamp(static_cast<double>(md->max_luminance.num)/md->max_luminance.den+0.5,1.0,10000.0));
            if(md->min_luminance.den>0&&md->min_luminance.num>=0)
                m.MinMasteringLuminance=static_cast<UINT>(std::clamp(static_cast<double>(md->min_luminance.num)/md->min_luminance.den*10000.0+0.5,0.0,1000000.0));
        }
    }
    if(const auto* sd=av_frame_get_side_data(frame,AV_FRAME_DATA_CONTENT_LIGHT_LEVEL);sd&&sd->size>=sizeof(AVContentLightMetadata)) {
        const auto* cll=reinterpret_cast<const AVContentLightMetadata*>(sd->data);
        if(cll->MaxCLL)m.MaxContentLightLevel=static_cast<UINT16>(std::min<unsigned>(cll->MaxCLL,10000u));
        if(cll->MaxFALL)m.MaxFrameAverageLightLevel=static_cast<UINT16>(std::min<unsigned>(cll->MaxFALL,10000u));
    }
    return m;
}
}
Renderer::Renderer() {
    const D3D_FEATURE_LEVEL levels[]={D3D_FEATURE_LEVEL_11_1,D3D_FEATURE_LEVEL_11_0,D3D_FEATURE_LEVEL_10_1,D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL level{};
    check_hresult(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT|D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
        levels,static_cast<UINT>(std::size(levels)),D3D11_SDK_VERSION,device_.put(),&level,context_.put()));
    device_.as<ID3D11Multithread>()->SetMultithreadProtected(TRUE); // the decoder uses the same device from its thread
    char note[64];std::snprintf(note,sizeof(note),"D3D11 feature level 0x%04x",static_cast<unsigned>(level));opennow_media_note(note);
    check_hresult(device_->CreateVertexShader(g_VideoVS,sizeof(g_VideoVS),nullptr,vertex_.put()));
    check_hresult(device_->CreatePixelShader(g_VideoPS,sizeof(g_VideoPS),nullptr,pixel_.put()));
    check_hresult(device_->CreateVertexShader(g_OverlayVS,sizeof(g_OverlayVS),nullptr,overlayVs_.put()));
    check_hresult(device_->CreatePixelShader(g_OverlayPS,sizeof(g_OverlayPS),nullptr,overlayPs_.put()));
    D3D11_BLEND_DESC blend{};
    blend.RenderTarget[0].BlendEnable=TRUE;
    blend.RenderTarget[0].SrcBlend=D3D11_BLEND_SRC_ALPHA;
    blend.RenderTarget[0].DestBlend=D3D11_BLEND_INV_SRC_ALPHA;
    blend.RenderTarget[0].BlendOp=D3D11_BLEND_OP_ADD;
    blend.RenderTarget[0].SrcBlendAlpha=D3D11_BLEND_ONE;
    blend.RenderTarget[0].DestBlendAlpha=D3D11_BLEND_INV_SRC_ALPHA;
    blend.RenderTarget[0].BlendOpAlpha=D3D11_BLEND_OP_ADD;
    blend.RenderTarget[0].RenderTargetWriteMask=D3D11_COLOR_WRITE_ENABLE_ALL;
    check_hresult(device_->CreateBlendState(&blend,overlayBlend_.put()));
    D3D11_BUFFER_DESC buffer{sizeof(Constants),D3D11_USAGE_DEFAULT,D3D11_BIND_CONSTANT_BUFFER,0,0,0};
    check_hresult(device_->CreateBuffer(&buffer,nullptr,constants_.put()));
    D3D11_SAMPLER_DESC sampler{};sampler.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU=sampler.AddressV=sampler.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;sampler.MaxLOD=D3D11_FLOAT32_MAX;
    check_hresult(device_->CreateSamplerState(&sampler,sampler_.put()));
    D2D1_FACTORY_OPTIONS options{};
    check_hresult(D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED,__uuidof(ID2D1Factory1),&options,d2dFactory_.put_void()));
    com_ptr<ID2D1Device> d2dDevice;check_hresult(d2dFactory_->CreateDevice(device_.as<IDXGIDevice>().get(),d2dDevice.put()));
    check_hresult(d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE,d2d_.put()));
    check_hresult(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,__uuidof(IDWriteFactory),reinterpret_cast<IUnknown**>(write_.put())));
    interface_=std::make_unique<Interface>(d2d_.get(),write_.get());
}
Renderer::~Renderer() {
    clearSrvCache();
    av_frame_free(&current_);
    // A window takes a new swap chain only once nothing of the old one is left, and the context frees things late.
    interface_.reset();if(d2d_)d2d_->SetTarget(nullptr);
    overlayCanvas_=nullptr;overlaySrv_=nullptr;overlayTex_=nullptr;
    canvas_=nullptr;target_=nullptr;swapChain_=nullptr;
    if(context_){context_->ClearState();context_->Flush();}
    if(frameWaitable_){CloseHandle(frameWaitable_);frameWaitable_=nullptr;}
}
void Renderer::clearSrvCache() noexcept {srvCache_.clear();srvTexture_=nullptr;}
void Renderer::attach(IUnknown* window,unsigned width,unsigned height) {
    width_=static_cast<float>(width);height_=static_cast<float>(height);
    const auto dxgi=device_.as<IDXGIDevice1>();com_ptr<IDXGIAdapter> adapter;com_ptr<IDXGIFactory2> factory;
    check_hresult(dxgi->GetAdapter(adapter.put()));check_hresult(adapter->GetParent(__uuidof(IDXGIFactory2),factory.put_void()));
    tearingSupported_=false;hdrOutput_=false;hdrRetry_=true;hasHdrMeta_=false;
    if(auto factory5=factory.try_as<IDXGIFactory5>()) {
        BOOL allow=FALSE;
        if(SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING,&allow,sizeof(allow)))&&allow)
            tearingSupported_=true;
    }
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width=width;desc.Height=height;desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;desc.SampleDesc.Count=1;
    desc.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;desc.BufferCount=2;desc.Scaling=DXGI_SCALING_STRETCH;
    desc.SwapEffect=DXGI_SWAP_EFFECT_FLIP_DISCARD;desc.AlphaMode=DXGI_ALPHA_MODE_IGNORE;
    desc.Flags=DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT|(tearingSupported_?DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING:0);
    HRESULT hr=factory->CreateSwapChainForCoreWindow(device_.get(),window,&desc,nullptr,swapChain_.put());
    if(FAILED(hr)&&tearingSupported_) {
        tearingSupported_=false;
        desc.Flags=DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
        hr=factory->CreateSwapChainForCoreWindow(device_.get(),window,&desc,nullptr,swapChain_.put());
    }
    if(FAILED(hr)) {
        desc.BufferCount=3;desc.Flags=0;
        hr=factory->CreateSwapChainForCoreWindow(device_.get(),window,&desc,nullptr,swapChain_.put());
    }
    check_hresult(hr);
    if(auto sc2=swapChain_.try_as<IDXGISwapChain2>()) {
        if(SUCCEEDED(sc2->SetMaximumFrameLatency(1)))frameWaitable_=sc2->GetFrameLatencyWaitableObject();
    }
    check_hresult(dxgi->SetMaximumFrameLatency(1));
    char note[96];std::snprintf(note,sizeof(note),"DXGI swapchain buffers=%u waitable=%d tearing=%d",
        desc.BufferCount,frameWaitable_?1:0,tearingSupported_?1:0);
    opennow_media_note(note);
    bindTargets();
}
void Renderer::resize(unsigned width,unsigned height) {
    if(target_&&(hdrOutput_||canvas_)&&width_==width&&height_==height)return;
    DXGI_SWAP_CHAIN_DESC1 desc{};check_hresult(swapChain_->GetDesc1(&desc));
    d2d_->SetTarget(nullptr);context_->OMSetRenderTargets(0,nullptr,nullptr);
    overlayCanvas_=nullptr;overlaySrv_=nullptr;overlayTex_=nullptr;
    target_=nullptr;canvas_=nullptr;
    // Direct2D and D3D11 can defer releasing internal back-buffer references until flushed.
    context_->ClearState();context_->Flush();
    check_hresult(swapChain_->ResizeBuffers(0,width,height,DXGI_FORMAT_UNKNOWN,desc.Flags));
    bindTargets();width_=static_cast<float>(width);height_=static_cast<float>(height);
    hdrRetry_=true;
}
void Renderer::setHdrOutput(bool enable) {
    if(enable==hdrOutput_)return;
    if(enable&&!hdrRetry_)return;
    auto sc3=swapChain_.try_as<IDXGISwapChain3>();
    if(!sc3){hdrRetry_=false;return;}
    if(enable) {
        UINT support=0;
        if(FAILED(sc3->CheckColorSpaceSupport(DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020,&support))||
           !(support&DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT)) {
            hdrRetry_=false;
            opennow_media_note("RENDER HDR10 color space not available on current output; waiting for HDMI switch");
            return;
        }
    }
    DXGI_SWAP_CHAIN_DESC1 desc{};check_hresult(swapChain_->GetDesc1(&desc));
    d2d_->SetTarget(nullptr);context_->OMSetRenderTargets(0,nullptr,nullptr);
    overlayCanvas_=nullptr;overlaySrv_=nullptr;overlayTex_=nullptr;
    target_=nullptr;canvas_=nullptr;
    context_->ClearState();context_->Flush();
    const DXGI_FORMAT format=enable?DXGI_FORMAT_R10G10B10A2_UNORM:DXGI_FORMAT_B8G8R8A8_UNORM;
    const DXGI_COLOR_SPACE_TYPE space=enable?DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020:DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    HRESULT hr=swapChain_->ResizeBuffers(0,desc.Width,desc.Height,format,desc.Flags);
    if(SUCCEEDED(hr))hr=sc3->SetColorSpace1(space);
    if(FAILED(hr)&&enable) {
        hdrRetry_=false;hdrOutput_=false;hasHdrMeta_=false;
        char note[96];std::snprintf(note,sizeof(note),"RENDER HDR10 swapchain switch failed hr=0x%08lx; staying SDR",static_cast<unsigned long>(hr));
        opennow_media_note(note);
        check_hresult(swapChain_->ResizeBuffers(0,desc.Width,desc.Height,DXGI_FORMAT_B8G8R8A8_UNORM,desc.Flags));
        (void)sc3->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
        bindTargets();
        return;
    }
    check_hresult(hr);
    hdrOutput_=enable;hasHdrMeta_=false;
    if(!enable) {
        if(auto sc4=swapChain_.try_as<IDXGISwapChain4>())(void)sc4->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_NONE,0,nullptr);
    }
    bindTargets();
    opennow_media_note(enable?"RENDER switched swapchain to HDR10 PQ (R10G10B10A2 BT.2020)":"RENDER switched swapchain to SDR (BGRA8 BT.709)");
}
void Renderer::applyHdrMetadata(const AVFrame* frame) {
    if(!hdrOutput_)return;
    auto sc4=swapChain_.try_as<IDXGISwapChain4>();
    if(!sc4)return;
    const auto meta=hdrMetadataFor(frame);
    if(hasHdrMeta_&&std::memcmp(&meta,&lastHdrMeta_,sizeof(meta))==0)return;
    if(SUCCEEDED(sc4->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10,sizeof(meta),const_cast<DXGI_HDR_METADATA_HDR10*>(&meta)))) {
        lastHdrMeta_=meta;hasHdrMeta_=true;
    }
}
void Renderer::ensureOverlay() {
    if(overlayTex_&&overlaySrv_&&overlayCanvas_)return;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width=static_cast<UINT>(width_);desc.Height=static_cast<UINT>(height_);
    desc.MipLevels=1;desc.ArraySize=1;desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;desc.SampleDesc.Count=1;
    desc.Usage=D3D11_USAGE_DEFAULT;desc.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
    check_hresult(device_->CreateTexture2D(&desc,nullptr,overlayTex_.put()));
    check_hresult(device_->CreateShaderResourceView(overlayTex_.get(),nullptr,overlaySrv_.put()));
    const D2D1_BITMAP_PROPERTIES1 props{{DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED},96,96,
        D2D1_BITMAP_OPTIONS_TARGET|D2D1_BITMAP_OPTIONS_CANNOT_DRAW,nullptr};
    check_hresult(d2d_->CreateBitmapFromDxgiSurface(overlayTex_.as<IDXGISurface>().get(),&props,overlayCanvas_.put()));
}
void Renderer::compositeOverlay() {
    auto* target=target_.get();
    context_->OMSetRenderTargets(1,&target,nullptr);
    const D3D11_VIEWPORT viewport{0,0,width_,height_,0,1};
    auto* srv=overlaySrv_.get();auto* sampler=sampler_.get();
    const float blendFactor[4]={0,0,0,0};
    context_->RSSetViewports(1,&viewport);context_->RSSetState(nullptr);
    context_->OMSetBlendState(overlayBlend_.get(),blendFactor,0xffffffff);
    context_->OMSetDepthStencilState(nullptr,0);context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(overlayVs_.get(),nullptr,0);
    context_->GSSetShader(nullptr,nullptr,0);context_->HSSetShader(nullptr,nullptr,0);context_->DSSetShader(nullptr,nullptr,0);
    context_->PSSetShader(overlayPs_.get(),nullptr,0);
    context_->PSSetShaderResources(2,1,&srv);context_->PSSetSamplers(0,1,&sampler);
    context_->Draw(3,0);
    ID3D11ShaderResourceView* none=nullptr;context_->PSSetShaderResources(2,1,&none);
    context_->OMSetBlendState(nullptr,nullptr,0xffffffff);
    context_->OMSetRenderTargets(0,nullptr,nullptr);
}
void Renderer::bindTargets() {
    com_ptr<ID3D11Texture2D> back;check_hresult(swapChain_->GetBuffer(0,__uuidof(ID3D11Texture2D),back.put_void()));
    check_hresult(device_->CreateRenderTargetView(back.get(),nullptr,target_.put()));
    if(hdrOutput_){canvas_=nullptr;return;}
    const D2D1_BITMAP_PROPERTIES1 properties{{DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_IGNORE},96,96,
        D2D1_BITMAP_OPTIONS_TARGET|D2D1_BITMAP_OPTIONS_CANNOT_DRAW,nullptr};
    check_hresult(d2d_->CreateBitmapFromDxgiSurface(back.as<IDXGISurface>().get(),&properties,canvas_.put()));
}
Renderer::DrawResult Renderer::draw(const opennow::Snapshot& view,const UiState& ui,VideoDecoder& decoder,std::uint64_t now) {
    // Waiting before taking the picture means the newest one is shown.
    if(frameWaitable_)WaitForSingleObjectEx(frameWaitable_,100,TRUE);
    const bool streaming=view.screen==opennow::Screen::streaming;
    if(streaming) {
        if(!wasStreaming_) {
            wasStreaming_=true;hdrRetry_=true;
            if(!requested_.empty()){covers_.want({});requested_.clear();}
            interface_->trimArt(); // keep backdrop for ending screen, free cover bitmaps for 4K decode headroom
        }
    } else {
        wasStreaming_=false;
        if(hdrOutput_)setHdrOutput(false);
        diagnostics::phase="art upload";
        updateArt(view,ui);
    }
    if(!target_||(!hdrOutput_&&!canvas_))bindTargets();
    diagnostics::phase="render";
    DrawResult result{};
    bool fullViewport=false;
    if(streaming) {
        result=drawVideo(decoder,fullViewport);
        if(!fullViewport) {
            auto* target=target_.get();
            context_->OMSetRenderTargets(1,&target,nullptr);
            const float black[4]={0,0,0,1};
            context_->ClearRenderTargetView(target,black);
            context_->OMSetRenderTargets(0,nullptr,nullptr);
        }
    } else {
        if(current_){clearSrvCache();av_frame_free(&current_);constantsKey_={};}
        auto* target=target_.get();
        context_->OMSetRenderTargets(1,&target,nullptr);
        const float nocturne[4]={.043f,.059f,.102f,1}; // #0B0F1A Nocturne deep shell
        context_->ClearRenderTargetView(target,nocturne);
        context_->OMSetRenderTargets(0,nullptr,nullptr);
    }
    // Zero-D2D fast path during clean gameplay: skip 2D target bind, draw, and flush completely.
    const bool needOverlay=!streaming||Interface::overGame(view,ui);
    if(needOverlay) {
        if(hdrOutput_) {
            ensureOverlay();
            d2d_->SetTarget(overlayCanvas_.get());d2d_->BeginDraw();
            const D2D1_COLOR_F clear{0,0,0,0};d2d_->Clear(&clear);
            d2d_->SetTransform(D2D1_MATRIX_3X2_F{{{width_/Interface::width,0,0,height_/Interface::height,0,0}}});
            diagnostics::phase="draw UI";
            try {interface_->draw(view,ui,now);}
            catch(...) {d2d_->EndDraw();d2d_->SetTarget(nullptr);throw;}
            const HRESULT drawn=d2d_->EndDraw();d2d_->SetTarget(nullptr);
            check_hresult(drawn);
            diagnostics::phase="composite UI";
            compositeOverlay();
        } else {
            d2d_->SetTarget(canvas_.get());d2d_->BeginDraw();
            d2d_->SetTransform(D2D1_MATRIX_3X2_F{{{width_/Interface::width,0,0,height_/Interface::height,0,0}}});
            diagnostics::phase="draw UI";
            try {interface_->draw(view,ui,now);}
            catch(...) {d2d_->EndDraw();d2d_->SetTarget(nullptr);throw;} // leaves Direct2D ready for the next try
            const HRESULT drawn=d2d_->EndDraw();d2d_->SetTarget(nullptr);
            check_hresult(drawn);
        }
    } else interface_->hidden();
    const bool useTearing=streaming&&tearingSupported_&&view.preferences.sync==opennow::SyncMode::vrr;
    diagnostics::phase="present";
    HRESULT presented=useTearing?swapChain_->Present(0,DXGI_PRESENT_ALLOW_TEARING):swapChain_->Present(1,0);
    if(FAILED(presented)&&useTearing)presented=swapChain_->Present(1,0);
    check_hresult(presented);
    return result;
}
Renderer::DrawResult Renderer::drawVideo(VideoDecoder& decoder,bool& fullViewport) {
    auto next=decoder.take();
    DrawResult result{next.frame!=nullptr,false,next.decodedAtUs};
    if(next.frame) {
        if(current_)av_frame_free(&current_);
        current_=next.frame;
    }
    if(!current_||!current_->data[0]||current_->width<=0||current_->height<=0){fullViewport=false;return result;}
    auto* texture=reinterpret_cast<ID3D11Texture2D*>(current_->data[0]);
    const UINT slice=static_cast<UINT>(reinterpret_cast<std::uintptr_t>(current_->data[1]));
    D3D11_TEXTURE2D_DESC surface{};texture->GetDesc(&surface);
    if(!surface.Width||!surface.Height){fullViewport=false;return result;}
    result.hdr=isHdr10Frame(*current_,surface);
    if(result.hdr!=hdrOutput_)setHdrOutput(result.hdr);
    if(result.hdr)applyHdrMetadata(current_);
    if(!target_)bindTargets();
    if(texture!=srvTexture_){clearSrvCache();srvTexture_=texture;}
    if(slice>=srvCache_.size())srvCache_.resize(static_cast<std::size_t>(slice)+1);
    auto& entry=srvCache_[slice];
    if(!entry.first||!entry.second) {
        const bool ten=surface.Format==DXGI_FORMAT_P010;
        D3D11_SHADER_RESOURCE_VIEW_DESC view{};view.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        view.Texture2DArray.MipLevels=1;view.Texture2DArray.ArraySize=1;view.Texture2DArray.FirstArraySlice=slice;
        view.Format=ten?DXGI_FORMAT_R16_UNORM:DXGI_FORMAT_R8_UNORM;
        HRESULT hr=device_->CreateShaderResourceView(texture,&view,entry.first.put());
        view.Format=ten?DXGI_FORMAT_R16G16_UNORM:DXGI_FORMAT_R8G8_UNORM;
        if(SUCCEEDED(hr))hr=device_->CreateShaderResourceView(texture,&view,entry.second.put());
        if(FAILED(hr)) {
            entry.first=nullptr;entry.second=nullptr;
            if(!viewFailed_){viewFailed_=true;char note[96];std::snprintf(note,sizeof(note),"RENDER cannot sample decoder surface hr=0x%08lx format=%d",static_cast<unsigned long>(hr),surface.Format);opennow_media_note(note);}
            fullViewport=false;return {};
        }
    }
    const ConstantsKey key{current_->width,current_->height,static_cast<int>(current_->colorspace),
        static_cast<int>(current_->color_range),surface.Width,surface.Height,surface.Format};
    if(!(key==constantsKey_)) {
        const auto constants=conversion(*current_,surface);
        context_->UpdateSubresource(constants_.get(),0,nullptr,&constants,0,0);
        constantsKey_=key;
    }
    auto* target=target_.get();
    context_->OMSetRenderTargets(1,&target,nullptr);
    const float scale=std::min(width_/current_->width,height_/current_->height),w=current_->width*scale,h=current_->height*scale;
    fullViewport=(w>=width_-1.f&&h>=height_-1.f);
    if(!fullViewport) {
        const float black[4]={0,0,0,1};
        context_->ClearRenderTargetView(target,black);
        fullViewport=true; // already cleared before drawing video
    }
    const D3D11_VIEWPORT viewport{(width_-w)/2,(height_-h)/2,w,h,0,1};
    ID3D11ShaderResourceView* resources[]={entry.first.get(),entry.second.get()};auto* buffer=constants_.get();auto* sampler=sampler_.get();
    // Direct2D shares this context and leaves its own state behind, so set everything.
    context_->RSSetViewports(1,&viewport);context_->RSSetState(nullptr);context_->OMSetBlendState(nullptr,nullptr,0xffffffff);
    context_->OMSetDepthStencilState(nullptr,0);context_->IASetInputLayout(nullptr);context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(vertex_.get(),nullptr,0);context_->VSSetConstantBuffers(0,1,&buffer);
    context_->GSSetShader(nullptr,nullptr,0);context_->HSSetShader(nullptr,nullptr,0);context_->DSSetShader(nullptr,nullptr,0);
    context_->PSSetShader(pixel_.get(),nullptr,0);context_->PSSetConstantBuffers(0,1,&buffer);
    context_->PSSetShaderResources(0,2,resources);context_->PSSetSamplers(0,1,&sampler);
    context_->Draw(3,0);
    ID3D11ShaderResourceView* none[2]{};context_->PSSetShaderResources(0,2,none); // the decoder writes these next
    context_->OMSetRenderTargets(0,nullptr,nullptr);
    return result;
}
// Downloads what this screen shows and uploads what has arrived, a little per picture so menus stay smooth.
void Renderer::updateArt(const opennow::Snapshot& view,const UiState& ui) {
    const auto wanted=interface_->artwork(view,ui);
    auto missing=wanted;std::erase_if(missing,[this](const std::string& url){return interface_->hasArt(url);});
    if(missing!=requested_){covers_.want(missing);requested_=std::move(missing);}
    Cover cover;
    for(int n=0;n<3&&covers_.take(cover);++n) {
        const D2D1_BITMAP_PROPERTIES1 properties{{DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED},96,96,D2D1_BITMAP_OPTIONS_NONE,nullptr};
        com_ptr<ID2D1Bitmap1> bitmap;
        if(SUCCEEDED(d2d_->CreateBitmap({cover.width,cover.height},cover.pixels.data(),cover.width*4,&properties,bitmap.put())))
            interface_->addArt(cover.url,std::move(bitmap),wanted);
    }
}
bool Renderer::overlayChanged(const opennow::Snapshot& view,const UiState& ui,std::uint64_t now) const {return interface_->changed(view,ui,now);}
void Renderer::trim() noexcept {
    interface_->forgetArt();requested_.clear();covers_.want({});
    if(auto d=device_.try_as<IDXGIDevice3>())d->Trim();
}
