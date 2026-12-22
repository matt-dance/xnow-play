// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "app.hpp"
#include <d2d1_3.h>
#include <d3d11_4.h>
#include <dwrite_3.h>
#include <dxgi1_4.h>
#include <string>
#include <winrt/base.h>
struct AVFrame;class VideoDecoder;
// Fixed 1920x1080 back buffer; the console scales it. UI thread only.
class Renderer {
public:
    Renderer();
    ~Renderer();
    void attach(IUnknown* coreWindow);
    const winrt::com_ptr<ID3D11Device>& device() const noexcept {return device_;}
    // Returns true when a new video picture was shown.
    bool draw(const opennow::Snapshot&,unsigned selected,VideoDecoder&);
    void trim() noexcept;
private:
    bool drawVideo(VideoDecoder&);
    void drawInterface(const opennow::Snapshot&,unsigned selected);
    void text(std::string_view,float x,float y,float width,IDWriteTextFormat*,float r,float g,float b,float a=1);
    void rectangle(float x,float y,float w,float h,float r,float g,float b,float a=1);
    void qr(const std::string&,float x,float y,float size);
    winrt::com_ptr<IDWriteTextFormat> format(float size,bool bold=false);
    winrt::com_ptr<ID3D11Device> device_;winrt::com_ptr<ID3D11DeviceContext> context_;
    winrt::com_ptr<IDXGISwapChain1> swapChain_;winrt::com_ptr<ID3D11RenderTargetView> target_;
    winrt::com_ptr<ID3D11VertexShader> vertex_;winrt::com_ptr<ID3D11PixelShader> pixel_;
    winrt::com_ptr<ID3D11Buffer> constants_;winrt::com_ptr<ID3D11SamplerState> sampler_;
    winrt::com_ptr<ID2D1DeviceContext> d2d_;winrt::com_ptr<ID2D1Bitmap1> canvas_;winrt::com_ptr<ID2D1SolidColorBrush> brush_;
    winrt::com_ptr<IDWriteFactory> write_;winrt::com_ptr<IDWriteTextFormat> large_,normal_,small_,item_;
    AVFrame* current_=nullptr;bool viewFailed_=false;
};
