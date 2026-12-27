// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "app.hpp"
#include "covers.hpp"
#include "interface.hpp"
#include <cstdint>
#include <d2d1_3.h>
#include <d3d11_4.h>
#include <dwrite_3.h>
#include <dxgi1_5.h>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include <winrt/base.h>
struct AVFrame;class VideoDecoder;
// The back buffer matches the display (up to 4K); the interface is laid out on a 1920x1080 grid and scaled.
// UI thread only.
class Renderer {
public:
    struct DrawResult { bool freshFrame=false,hdr=false; std::uint64_t decodedAtUs=0; };
    Renderer();
    ~Renderer();
    void attach(IUnknown* coreWindow,unsigned width,unsigned height);
    void resize(unsigned width,unsigned height);
    void notifyDisplayChanged() noexcept {hdrRetry_=true;}
    const winrt::com_ptr<ID3D11Device>& device() const noexcept {return device_;}
    bool tearingSupported() const noexcept {return tearingSupported_;}
    // Shows the newest video picture, the interface or both. Says whether the video picture was a new one.
    DrawResult draw(const opennow::Snapshot&,const UiState&,VideoDecoder&,std::uint64_t nowUs);
    // While streaming: true when the menu or statistics over the game look different from the last picture.
    bool overlayChanged(const opennow::Snapshot&,const UiState&,std::uint64_t nowUs) const;
    void trim() noexcept;
    // The graphics device is gone, for example after a driver reset. Only a new Renderer can draw again.
    bool deviceLost() const noexcept {return device_->GetDeviceRemovedReason()!=S_OK;}
private:
    DrawResult drawVideo(VideoDecoder&,bool& fullViewport);
    void setHdrOutput(bool enable);
    void applyHdrMetadata(const AVFrame*);
    void ensureOverlay();
    void compositeOverlay();
    void bindTargets();
    void clearSrvCache() noexcept;
    void updateArt(const opennow::Snapshot&,const UiState&);
    struct ConstantsKey {
        int width=0,height=0,colorspace=0,colorRange=0;
        UINT surfaceWidth=0,surfaceHeight=0;DXGI_FORMAT format=DXGI_FORMAT_UNKNOWN;
        bool operator==(const ConstantsKey&) const=default;
    };
    winrt::com_ptr<ID3D11Device> device_;winrt::com_ptr<ID3D11DeviceContext> context_;
    winrt::com_ptr<IDXGISwapChain1> swapChain_;winrt::com_ptr<ID3D11RenderTargetView> target_;
    HANDLE frameWaitable_=nullptr;bool tearingSupported_=false,hdrOutput_=false,hdrRetry_=true,hasHdrMeta_=false;
    DXGI_HDR_METADATA_HDR10 lastHdrMeta_{};
    winrt::com_ptr<ID3D11VertexShader> vertex_,overlayVs_;winrt::com_ptr<ID3D11PixelShader> pixel_,overlayPs_;
    winrt::com_ptr<ID3D11Buffer> constants_;winrt::com_ptr<ID3D11SamplerState> sampler_;
    winrt::com_ptr<ID3D11BlendState> overlayBlend_;
    winrt::com_ptr<ID3D11Texture2D> overlayTex_;winrt::com_ptr<ID3D11ShaderResourceView> overlaySrv_;
    winrt::com_ptr<ID2D1Bitmap1> overlayCanvas_;
    ConstantsKey constantsKey_{};
    ID3D11Texture2D* srvTexture_=nullptr;
    std::vector<std::pair<winrt::com_ptr<ID3D11ShaderResourceView>,winrt::com_ptr<ID3D11ShaderResourceView>>> srvCache_;
    winrt::com_ptr<ID2D1Factory1> d2dFactory_;
    winrt::com_ptr<ID2D1DeviceContext> d2d_;winrt::com_ptr<ID2D1Bitmap1> canvas_;
    winrt::com_ptr<IDWriteFactory> write_;
    std::unique_ptr<Interface> interface_;
    Covers covers_;std::vector<std::string> requested_;
    float width_=1920,height_=1080;
    AVFrame* current_=nullptr;bool viewFailed_=false,wasStreaming_=false;
};
