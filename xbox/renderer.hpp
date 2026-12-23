// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "app.hpp"
#include "covers.hpp"
#include <cstdint>
#include <d2d1_3.h>
#include <d3d11_4.h>
#include <dwrite_3.h>
#include <dxgi1_5.h>
#include <map>
#include <string>
#include <utility>
#include <vector>
#include <winrt/base.h>
struct AVFrame;class VideoDecoder;
// The back buffer matches the display (up to 4K); the interface is laid out on a 1920x1080 grid and scaled.
// UI thread only.
enum class ConsoleTab : unsigned { myGames=0, allGames=1, search=2, settings=3 };
struct UiState {
    ConsoleTab tab=ConsoleTab::myGames;
    unsigned selected=0;
    unsigned settingRow=0;
    std::string searchInput;
    bool searchOnResults=false;
    unsigned keyRow=1,keyCol=0;
    bool detailsOpen=false;
    bool accountOpen=false;
    bool quickOverlayOpen=false;
    unsigned quickRow=0;
};
class Renderer {
public:
    struct DrawResult { bool freshFrame=false; std::uint64_t decodedAtUs=0; };
    Renderer();
    ~Renderer();
    void attach(IUnknown* coreWindow,unsigned width,unsigned height);
    const winrt::com_ptr<ID3D11Device>& device() const noexcept {return device_;}
    bool tearingSupported() const noexcept {return tearingSupported_;}
    // Renders video and/or Console Mode UI, returning whether a fresh video picture was presented.
    DrawResult draw(const opennow::Snapshot&,const UiState&,VideoDecoder&);
    void trim() noexcept;
private:
    DrawResult drawVideo(VideoDecoder&,bool& fullViewport);
    void clearSrvCache() noexcept;
    void drawInterface(const opennow::Snapshot&,const UiState&);
    void drawBackdrop(const opennow::Snapshot&,const UiState&);
    void drawTopHud(const opennow::Snapshot&,const UiState&);
    void drawBottomDock(const opennow::Snapshot&,const UiState&);
    void drawCatalog(const opennow::Snapshot&,const UiState&);
    void drawSearch(const opennow::Snapshot&,const UiState&);
    void drawSettings(const opennow::Snapshot&,unsigned row);
    void drawDetailsModal(const opennow::Snapshot&,unsigned selected);
    void drawAccountModal(const opennow::Snapshot&);
    void drawQuickOverlay(const opennow::Snapshot&,unsigned quickRow);
    void drawStatsHud(const opennow::Snapshot&);
    void drawGameTile(const opennow::LibraryItem&,float x,float y,float w,float h,bool focus,bool featured,bool showOwnedBadge);
    void updateCovers(const opennow::Snapshot&,const UiState&);
    void text(std::string_view,float x,float y,float width,IDWriteTextFormat*,float r,float g,float b,float a=1,
              DWRITE_TEXT_ALIGNMENT align=DWRITE_TEXT_ALIGNMENT_LEADING,float height=1080);
    void rectangle(float x,float y,float w,float h,float r,float g,float b,float a=1);
    void roundedRect(float x,float y,float w,float h,float radius,float r,float g,float b,float a=1);
    void roundedStroke(float x,float y,float w,float h,float radius,float stroke,float r,float g,float b,float a=1);
    void vGradient(float x,float y,float w,float h,float radius,const D2D1_COLOR_F& top,const D2D1_COLOR_F& bottom);
    void drawBitmapCover(ID2D1Bitmap1*,float x,float y,float w,float h,float radius,float opacity=1.f);
    void qr(const std::string&,float x,float y,float size);
    winrt::com_ptr<IDWriteTextFormat> format(float size,bool bold=false,bool noWrap=false);
    winrt::com_ptr<ID3D11Device> device_;winrt::com_ptr<ID3D11DeviceContext> context_;
    winrt::com_ptr<IDXGISwapChain1> swapChain_;winrt::com_ptr<ID3D11RenderTargetView> target_;
    HANDLE frameWaitable_=nullptr;bool tearingSupported_=false;
    winrt::com_ptr<ID3D11VertexShader> vertex_;winrt::com_ptr<ID3D11PixelShader> pixel_;
    winrt::com_ptr<ID3D11Buffer> constants_;winrt::com_ptr<ID3D11SamplerState> sampler_;
    ID3D11Texture2D* srvTexture_=nullptr;
    std::vector<std::pair<winrt::com_ptr<ID3D11ShaderResourceView>,winrt::com_ptr<ID3D11ShaderResourceView>>> srvCache_;
    winrt::com_ptr<ID2D1Factory1> d2dFactory_;
    winrt::com_ptr<ID2D1DeviceContext> d2d_;winrt::com_ptr<ID2D1Bitmap1> canvas_;winrt::com_ptr<ID2D1SolidColorBrush> brush_;
    winrt::com_ptr<IDWriteFactory> write_;
    winrt::com_ptr<IDWriteTextFormat> large_,headline_,title_,normal_,item_,caption_,small_,micro_,pill_;
    Covers covers_;
    std::vector<std::string> requested_;
    std::map<std::string,winrt::com_ptr<ID2D1Bitmap1>> bitmaps_;
    float width_=1920,height_=1080;
    AVFrame* current_=nullptr;bool viewFailed_=false;
};
