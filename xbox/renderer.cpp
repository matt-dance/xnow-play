// SPDX-License-Identifier: GPL-3.0-or-later
#include "renderer.hpp"
#include "library_grid.hpp"
#include "platform.h"
#include "vendor/qrcodegen.h"
#include "video_decoder.hpp"
#include "video_ps.h"
#include "video_vs.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <vector>
extern "C" {
#include <libavutil/frame.h>
}
using winrt::check_hresult;using winrt::com_ptr;
namespace {
constexpr float W=1920,H=1080; // virtual Console Mode layout grid
struct Constants {float r[4],g[4],b[4],uvScale[2],chromaMax[2];};
static_assert(sizeof(Constants)==64);
Constants conversion(const AVFrame& frame,const D3D11_TEXTURE2D_DESC& surface) {
    const bool sd=frame.colorspace==AVCOL_SPC_BT470BG||frame.colorspace==AVCOL_SPC_SMPTE170M,full=frame.color_range==AVCOL_RANGE_JPEG;
    const float kr=sd?0.299f:0.2126f,kb=sd?0.114f:0.0722f,kg=1-kr-kb;
    // P010 keeps 10-bit samples in the high bits of 16, so its code points sit at n*64/65535, not n/255.
    const bool ten=surface.Format==DXGI_FORMAT_P010;const float unit=ten?64.f/65535:1.f/255,scale=ten?4.f:1.f,top=ten?1023.f:255.f;
    const float y=1/(unit*(full?top:219*scale)),c=1/(unit*(full?top:224*scale)),y0=full?0.f:16*scale*unit,c0=128*scale*unit;
    const float rv=2*(1-kr)*c,bu=2*(1-kb)*c,gu=-2*(1-kb)*kb/kg*c,gv=-2*(1-kr)*kr/kg*c;
    Constants k{{y,0,rv,-y*y0-rv*c0},{y,gu,gv,-y*y0-(gu+gv)*c0},{y,bu,0,-y*y0-bu*c0},{},{}};
    k.uvScale[0]=static_cast<float>(frame.width)/surface.Width;k.uvScale[1]=static_cast<float>(frame.height)/surface.Height;
    k.chromaMax[0]=k.uvScale[0]-1.f/surface.Width;k.chromaMax[1]=k.uvScale[1]-1.f/surface.Height;
    return k;
}
struct Rgb { float r,g,b; };
Rgb storeColor(std::string_view store) {
    if(store.find("Steam")!=std::string_view::npos)return {.15f,.24f,.35f};
    if(store.find("Xbox")!=std::string_view::npos)return {.06f,.49f,.25f};
    if(store.find("Epic")!=std::string_view::npos)return {.16f,.18f,.22f};
    if(store.find("Ubisoft")!=std::string_view::npos)return {.20f,.33f,.76f};
    if(store.find("Battle")!=std::string_view::npos)return {.14f,.44f,.72f};
    if(store.find("GOG")!=std::string_view::npos)return {.44f,.23f,.80f};
    if(store.find("EA")!=std::string_view::npos)return {.76f,.22f,.24f};
    return {.20f,.24f,.34f};
}
std::string localClock() {
    SYSTEMTIME st{};GetLocalTime(&st);
    char buf[16];std::snprintf(buf,sizeof(buf),"%02u:%02u",static_cast<unsigned>(st.wHour),static_cast<unsigned>(st.wMinute));
    return buf;
}
std::string activeRegionLabel(const opennow::Snapshot& v) {
    if(v.preferences.region.empty()) {
        unsigned best=0;std::string name="Auto";
        for(const auto& r:v.regions)if(r.latencyMs>0&&(best==0||r.latencyMs<best)){best=r.latencyMs;name=r.name;}
        return best>0?name+" ("+std::to_string(best)+" ms)":"Auto";
    }
    for(const auto& r:v.regions)if(r.name==v.preferences.region)
        return r.latencyMs>0?r.name+" ("+std::to_string(r.latencyMs)+" ms)":r.name;
    return v.preferences.region;
}
const char* tabTitle(ConsoleTab tab) {
    switch(tab) {
    case ConsoleTab::myGames: return "My games";
    case ConsoleTab::allGames: return "All games";
    case ConsoleTab::search: return "Search";
    case ConsoleTab::settings: return "Settings";
    }
    return "My games";
}
std::string formatMs(unsigned us) {
    char buf[24];std::snprintf(buf,sizeof(buf),"%.1f ms",us/1000.0);return buf;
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
    D3D11_BUFFER_DESC buffer{sizeof(Constants),D3D11_USAGE_DEFAULT,D3D11_BIND_CONSTANT_BUFFER,0,0,0};
    check_hresult(device_->CreateBuffer(&buffer,nullptr,constants_.put()));
    D3D11_SAMPLER_DESC sampler{};sampler.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU=sampler.AddressV=sampler.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;sampler.MaxLOD=D3D11_FLOAT32_MAX;
    check_hresult(device_->CreateSamplerState(&sampler,sampler_.put()));
    D2D1_FACTORY_OPTIONS options{};
    check_hresult(D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED,__uuidof(ID2D1Factory1),&options,d2dFactory_.put_void()));
    com_ptr<ID2D1Device> d2dDevice;check_hresult(d2dFactory_->CreateDevice(device_.as<IDXGIDevice>().get(),d2dDevice.put()));
    check_hresult(d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE,d2d_.put()));
    const D2D1_COLOR_F white{1,1,1,1};check_hresult(d2d_->CreateSolidColorBrush(&white,nullptr,brush_.put()));
    d2d_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    check_hresult(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,__uuidof(IDWriteFactory),reinterpret_cast<IUnknown**>(write_.put())));
    large_=format(48,true,false);
    headline_=format(40,true,true);
    title_=format(28,true,true);
    normal_=format(25,false,false);
    item_=format(24,true,true);
    caption_=format(20,true,true);
    small_=format(19,false,false);
    micro_=format(16,true,true);
    pill_=format(18,true,true);
}
Renderer::~Renderer() {
    clearSrvCache();
    av_frame_free(&current_);
    if(frameWaitable_){CloseHandle(frameWaitable_);frameWaitable_=nullptr;}
}
void Renderer::clearSrvCache() noexcept {srvCache_.clear();srvTexture_=nullptr;}
com_ptr<IDWriteTextFormat> Renderer::format(float size,bool bold,bool noWrap) {
    com_ptr<IDWriteTextFormat> f;
    check_hresult(write_->CreateTextFormat(L"Segoe UI",nullptr,bold?DWRITE_FONT_WEIGHT_SEMI_BOLD:DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_FONT_STYLE_NORMAL,DWRITE_FONT_STRETCH_NORMAL,size,L"en-US",f.put()));
    if(noWrap) {
        check_hresult(f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP));
        com_ptr<IDWriteInlineObject> ellipsis;
        check_hresult(write_->CreateEllipsisTrimmingSign(f.get(),ellipsis.put()));
        const DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER,0,0};
        check_hresult(f->SetTrimming(&trim,ellipsis.get()));
    }
    return f;
}
void Renderer::attach(IUnknown* window,unsigned width,unsigned height) {
    width_=static_cast<float>(width);height_=static_cast<float>(height);
    const auto dxgi=device_.as<IDXGIDevice1>();com_ptr<IDXGIAdapter> adapter;com_ptr<IDXGIFactory2> factory;
    check_hresult(dxgi->GetAdapter(adapter.put()));check_hresult(adapter->GetParent(__uuidof(IDXGIFactory2),factory.put_void()));
    tearingSupported_=false;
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
    com_ptr<ID3D11Texture2D> back;check_hresult(swapChain_->GetBuffer(0,__uuidof(ID3D11Texture2D),back.put_void()));
    check_hresult(device_->CreateRenderTargetView(back.get(),nullptr,target_.put()));
    const D2D1_BITMAP_PROPERTIES1 properties{{DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_IGNORE},96,96,
        D2D1_BITMAP_OPTIONS_TARGET|D2D1_BITMAP_OPTIONS_CANNOT_DRAW,nullptr};
    check_hresult(d2d_->CreateBitmapFromDxgiSurface(back.as<IDXGISurface>().get(),&properties,canvas_.put()));
}
Renderer::DrawResult Renderer::draw(const opennow::Snapshot& view,const UiState& ui,VideoDecoder& decoder) {
    if(frameWaitable_)WaitForSingleObjectEx(frameWaitable_,100,TRUE);
    const bool streaming=view.screen==opennow::Screen::streaming;
    if(!streaming)updateCovers(view,ui);
    auto* target=target_.get();
    context_->OMSetRenderTargets(1,&target,nullptr);
    DrawResult result{};
    bool fullViewport=false;
    if(streaming) {
        result=drawVideo(decoder,fullViewport);
        if(!fullViewport) {
            const float black[4]={0,0,0,1};
            context_->ClearRenderTargetView(target,black);
        }
    } else {
        if(current_){clearSrvCache();av_frame_free(&current_);}
        const float nocturne[4]={.043f,.059f,.102f,1}; // #0B0F1A Nocturne deep shell
        context_->ClearRenderTargetView(target,nocturne);
    }
    context_->OMSetRenderTargets(0,nullptr,nullptr);
    // Zero-D2D fast path during clean gameplay: skip 2D target bind, draw, and flush completely.
    const bool needOverlay=!streaming||view.preferences.stats||!view.inputReady||ui.quickOverlayOpen;
    if(needOverlay) {
        d2d_->SetTarget(canvas_.get());d2d_->BeginDraw();
        d2d_->SetTransform(D2D1_MATRIX_3X2_F{{{width_/W,0,0,height_/H,0,0}}});
        drawInterface(view,ui);
        const HRESULT drawn=d2d_->EndDraw();d2d_->SetTarget(nullptr);
        check_hresult(drawn);
    }
    const bool useTearing=streaming&&tearingSupported_&&view.preferences.sync==opennow::SyncMode::vrr;
    HRESULT presented=useTearing?swapChain_->Present(0,DXGI_PRESENT_ALLOW_TEARING):swapChain_->Present(1,0);
    if(FAILED(presented)&&useTearing)presented=swapChain_->Present(1,0);
    check_hresult(presented);
    return result;
}
Renderer::DrawResult Renderer::drawVideo(VideoDecoder& decoder,bool& fullViewport) {
    auto next=decoder.take();
    DrawResult result{next.frame!=nullptr,next.decodedAtUs};
    if(next.frame) {
        if(current_)av_frame_free(&current_);
        current_=next.frame;
    }
    if(!current_){fullViewport=false;return result;}
    auto* texture=reinterpret_cast<ID3D11Texture2D*>(current_->data[0]);
    const UINT slice=static_cast<UINT>(reinterpret_cast<std::uintptr_t>(current_->data[1]));
    D3D11_TEXTURE2D_DESC surface{};texture->GetDesc(&surface);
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
    const auto constants=conversion(*current_,surface);context_->UpdateSubresource(constants_.get(),0,nullptr,&constants,0,0);
    const float scale=std::min(width_/current_->width,height_/current_->height),w=current_->width*scale,h=current_->height*scale;
    fullViewport=(w>=width_-1.f&&h>=height_-1.f);
    if(!fullViewport) {
        const float black[4]={0,0,0,1};
        context_->ClearRenderTargetView(target_.get(),black);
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
    return result;
}
void Renderer::text(std::string_view value,float x,float y,float width,IDWriteTextFormat* f,float r,float g,float b,float a,
                    DWRITE_TEXT_ALIGNMENT align,float height) {
    if(value.empty())return;
    const auto wide=winrt::to_hstring(value);
    f->SetTextAlignment(align);
    brush_->SetColor(D2D1_COLOR_F{r,g,b,a});
    d2d_->DrawText(wide.c_str(),wide.size(),f,D2D1_RECT_F{x,y,x+width,std::min(H,y+height)},brush_.get(),
                   D2D1_DRAW_TEXT_OPTIONS_CLIP,DWRITE_MEASURING_MODE_NATURAL);
    if(align!=DWRITE_TEXT_ALIGNMENT_LEADING)f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
}
void Renderer::rectangle(float x,float y,float w,float h,float r,float g,float b,float a) {
    brush_->SetColor(D2D1_COLOR_F{r,g,b,a});d2d_->FillRectangle(D2D1_RECT_F{x,y,x+w,y+h},brush_.get());
}
void Renderer::roundedRect(float x,float y,float w,float h,float radius,float r,float g,float b,float a) {
    brush_->SetColor(D2D1_COLOR_F{r,g,b,a});
    d2d_->FillRoundedRectangle(D2D1_ROUNDED_RECT{{x,y,x+w,y+h},radius,radius},brush_.get());
}
void Renderer::roundedStroke(float x,float y,float w,float h,float radius,float stroke,float r,float g,float b,float a) {
    brush_->SetColor(D2D1_COLOR_F{r,g,b,a});
    d2d_->DrawRoundedRectangle(D2D1_ROUNDED_RECT{{x,y,x+w,y+h},radius,radius},brush_.get(),stroke);
}
void Renderer::vGradient(float x,float y,float w,float h,float radius,const D2D1_COLOR_F& top,const D2D1_COLOR_F& bottom) {
    const D2D1_GRADIENT_STOP stops[]={{0.f,top},{1.f,bottom}};
    com_ptr<ID2D1GradientStopCollection> collection;
    if(FAILED(d2d_->CreateGradientStopCollection(stops,2,D2D1_GAMMA_2_2,D2D1_EXTEND_MODE_CLAMP,collection.put())))return;
    const D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES props{{x,y},{x,y+h}};
    com_ptr<ID2D1LinearGradientBrush> grad;
    if(FAILED(d2d_->CreateLinearGradientBrush(&props,nullptr,collection.get(),grad.put())))return;
    if(radius>0.5f)d2d_->FillRoundedRectangle(D2D1_ROUNDED_RECT{{x,y,x+w,y+h},radius,radius},grad.get());
    else d2d_->FillRectangle(D2D1_RECT_F{x,y,x+w,y+h},grad.get());
}
void Renderer::drawBitmapCover(ID2D1Bitmap1* bitmap,float x,float y,float w,float h,float radius,float opacity) {
    if(!bitmap)return;
    const auto size=bitmap->GetSize();
    if(size.width<=0||size.height<=0)return;
    // Aspect-fill (cover crop) centered so cards and hero backdrops look edge-to-edge crisp.
    const float ratio=std::max(w/size.width,h/size.height);
    const float sw=w/ratio,sh=h/ratio;
    const float sx=(size.width-sw)/2,sy=(size.height-sh)/2;
    const D2D1_RECT_F dest{x,y,x+w,y+h},src{sx,sy,sx+sw,sy+sh};
    if(radius>0.5f) {
        com_ptr<ID2D1RoundedRectangleGeometry> geom;
        if(SUCCEEDED(d2dFactory_->CreateRoundedRectangleGeometry(D2D1_ROUNDED_RECT{dest,radius,radius},geom.put()))) {
            D2D1_LAYER_PARAMETERS1 params{};
            params.contentBounds=dest;params.geometricMask=geom.get();
            params.maskAntialiasMode=D2D1_ANTIALIAS_MODE_PER_PRIMITIVE;
            params.maskTransform=D2D1_MATRIX_3X2_F{{{1,0,0,1,0,0}}};
            params.opacity=1.f;params.layerOptions=D2D1_LAYER_OPTIONS1_NONE;
            d2d_->PushLayer(&params,nullptr);
            d2d_->DrawBitmap(bitmap,&dest,opacity,D2D1_INTERPOLATION_MODE_LINEAR,&src,nullptr);
            d2d_->PopLayer();
            return;
        }
    }
    d2d_->DrawBitmap(bitmap,&dest,opacity,D2D1_INTERPOLATION_MODE_LINEAR,&src,nullptr);
}
void Renderer::qr(const std::string& value,float x,float y,float size) {
    std::vector<std::uint8_t> code(qrcodegen_BUFFER_LEN_MAX),scratch(qrcodegen_BUFFER_LEN_MAX);
    if(value.empty()||!qrcodegen_encodeText(value.c_str(),scratch.data(),code.data(),qrcodegen_Ecc_MEDIUM,1,40,qrcodegen_Mask_AUTO,true))return;
    const int n=qrcodegen_getSize(code.data());const float cell=std::floor(size/(n+8)),edge=cell*(n+8);
    roundedRect(x,y,edge,edge,24,1,1,1,1);
    for(int j=0;j<n;++j)for(int i=0;i<n;++i)if(qrcodegen_getModule(code.data(),i,j))rectangle(x+(i+4)*cell,y+(j+4)*cell,cell,cell,.043f,.059f,.102f,1);
}
void Renderer::updateCovers(const opennow::Snapshot& v,const UiState& ui) {
    if(v.screen!=opennow::Screen::library) {
        if(!requested_.empty()){covers_.request({});requested_.clear();bitmaps_.clear();}
        return;
    }
    const auto count=static_cast<unsigned>(v.games.size());
    std::vector<std::string> wanted;
    const auto addWanted=[&](const std::string& url){
        if(!url.empty()&&std::find(wanted.begin(),wanted.end(),url)==wanted.end())wanted.push_back(url);
    };
    if(count) {
        const unsigned sel=std::min(ui.selected,count-1);
        // Priority 1: Focused game's hero backdrop and cover art.
        addWanted(v.games[sel].hero);
        addWanted(v.games[sel].art);
        const bool featured=(ui.tab==ConsoleTab::myGames||ui.tab==ConsoleTab::allGames)&&v.page==0;
        const unsigned topRow=ui.tab==ConsoleTab::search?(sel/consoleGrid::columns):consoleGrid::firstRow(sel,featured);
        const unsigned visRows=ui.tab==ConsoleTab::search?1:consoleGrid::visibleRows;
        for(unsigned r=topRow;r<topRow+visRows;++r) {
            const unsigned start=consoleGrid::rowStart(r,featured);
            const unsigned len=consoleGrid::rowLength(r,count,featured);
            for(unsigned i=start;i<start+len;++i) {
                if(featured&&i==0)addWanted(v.games[i].hero);
                addWanted(v.games[i].art);
            }
        }
    }
    if(wanted!=requested_) {
        requested_=wanted;
        // Keep cache bounded (~32 textures) while preserving currently needed art.
        if(bitmaps_.size()>32) {
            std::erase_if(bitmaps_,[&](const auto& entry){
                return std::find(wanted.begin(),wanted.end(),entry.first)==wanted.end();
            });
        }
        std::deque<std::string> missing;
        for(const auto& url:wanted)if(!bitmaps_.contains(url))missing.push_back(url);
        covers_.request(std::move(missing));
    }
    // Upload up to 2 decoded covers per frame so hero backdrop + row appear swiftly without stutter.
    for(int uploads=0;uploads<2;++uploads) {
        Cover cover;
        if(!covers_.take(cover))break;
        D2D1_BITMAP_PROPERTIES1 properties{};
        properties.pixelFormat={DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED};
        properties.dpiX=properties.dpiY=96;
        com_ptr<ID2D1Bitmap1> bitmap;
        if(SUCCEEDED(d2d_->CreateBitmap({cover.width,cover.height},cover.pixels.data(),cover.width*4,&properties,bitmap.put())))
            bitmaps_.emplace(std::move(cover.url),std::move(bitmap));
        else opennow_media_note("ART texture upload failed");
    }
}
void Renderer::drawBackdrop(const opennow::Snapshot& v,const UiState& ui) {
    // Base Nocturne gradient (#0D1324 -> #080C15)
    vGradient(0,0,W,H,0,{.06f,.09f,.16f,1},{.035f,.048f,.085f,1});
    // Subtle sky-cyan atmospheric bloom in top-center
    vGradient(0,0,W,420,0,{.12f,.24f,.38f,.22f},{.043f,.059f,.102f,0});
    if(v.screen==opennow::Screen::library&&!v.games.empty()) {
        const auto& game=v.games[std::min(ui.selected,static_cast<unsigned>(v.games.size()-1))];
        ID2D1Bitmap1* bg=nullptr;
        if(!game.hero.empty())if(auto it=bitmaps_.find(game.hero);it!=bitmaps_.end())bg=it->second.get();
        if(!bg&&!game.art.empty())if(auto it=bitmaps_.find(game.art);it!=bitmaps_.end())bg=it->second.get();
        if(bg) {
            drawBitmapCover(bg,0,0,W,H,0,.44f);
            // Rich atmospheric dark vignette so the translucent glass shell reads crisply.
            vGradient(0,0,W,H,0,{.043f,.059f,.102f,.52f},{.043f,.059f,.102f,.90f});
        }
    }
}
void Renderer::drawTopHud(const opennow::Snapshot& v,const UiState& ui) {
    constexpr float y=32,h=56,r=28;
    // Left floating capsule: Brand / Account status
    roundedRect(76,y,390,h,r,.07f,.10f,.17f,.78f);
    roundedStroke(76,y,390,h,r,1,1,1,1,.12f);
    // Avatar circle + mint status dot
    brush_->SetColor(D2D1_COLOR_F{.498f,.831f,1.f,.22f});
    d2d_->FillEllipse(D2D1_ELLIPSE{{108,y+h/2},18,18},brush_.get());
    text("ON",90,y+17,36,micro_.get(),.80f,.93f,1.f,1,DWRITE_TEXT_ALIGNMENT_CENTER,24);
    brush_->SetColor(D2D1_COLOR_F{.431f,.906f,.718f,1});
    d2d_->FillEllipse(D2D1_ELLIPSE{{142,y+h/2},5,5},brush_.get());
    std::string accountLabel=v.limits.plan.loaded&&v.limits.plan.tier[0]?v.limits.plan.tier:"Connected";
    text(accountLabel,156,y+14,155,pill_.get(),1,1,1,.95f,DWRITE_TEXT_ALIGNMENT_LEADING,28);
    text("View  Account",322,y+17,132,micro_.get(),1,1,1,.55f,DWRITE_TEXT_ALIGNMENT_TRAILING,24);

    // Center floating capsule: Active section title
    roundedRect(790,y,340,h,r,.07f,.10f,.17f,.78f);
    roundedStroke(790,y,340,h,r,1,1,1,1,.12f);
    text(tabTitle(ui.tab),808,y+13,304,item_.get(),1,1,1,.96f,DWRITE_TEXT_ALIGNMENT_CENTER,30);

    // Right floating capsule: Active Region / Stream Profile / Local Clock
    auto profile=v.preferences;opennow::constrain(profile,v.limits);
    std::string streamSpec=std::to_string(profile.height)+"p "+std::to_string(profile.fps)+
        (opennow::usesHevc(profile)?" · HEVC":" · H.264");
    if(profile.sync==opennow::SyncMode::vsync120)streamSpec+=" · 120Hz";
    else if(profile.sync==opennow::SyncMode::vrr&&tearingSupported_)streamSpec+=" · VRR";
    const std::string rightInfo=activeRegionLabel(v)+"   ·   "+streamSpec+"   ·   "+localClock();
    roundedRect(1260,y,584,h,r,.07f,.10f,.17f,.78f);
    roundedStroke(1260,y,584,h,r,1,1,1,1,.12f);
    text(rightInfo,1284,y+16,536,pill_.get(),.90f,.93f,.98f,.92f,DWRITE_TEXT_ALIGNMENT_CENTER,26);
}
void Renderer::drawBottomDock(const opennow::Snapshot& v,const UiState& ui) {
    constexpr float y=978,h=60,r=30;
    // Bottom-left context actions capsule
    roundedRect(76,y,450,h,r,.07f,.10f,.17f,.78f);
    roundedStroke(76,y,450,h,r,1,1,1,1,.12f);
    if(ui.tab==ConsoleTab::settings) {
        text(v.measuring?"Measuring data centers...":"X  Measure Ping    ·    Left / Right  Adjust",
             98,y+18,406,pill_.get(),.86f,.90f,.96f,.90f,DWRITE_TEXT_ALIGNMENT_LEADING,26);
    } else if(ui.tab==ConsoleTab::search) {
        text(ui.searchOnResults?"A  Play   ·   X  Details   ·   B  Keyboard":"A  Type   ·   X  Del   ·   Y  Search",
             98,y+18,406,pill_.get(),.86f,.90f,.96f,.90f,DWRITE_TEXT_ALIGNMENT_LEADING,26);
    } else {
        std::string leftHint="X  Details   ·   Y  Search";
        if(v.page||v.hasNext)leftHint+="   ·   LT/RT  Page";
        text(leftHint,98,y+18,406,pill_.get(),.86f,.90f,.96f,.90f,DWRITE_TEXT_ALIGNMENT_LEADING,26);
    }

    // Center floating tab switcher dock: [LB] My games | All games | Search | Settings [RB]
    constexpr float dockX=580,dockW=760;
    roundedRect(dockX,y,dockW,h,r,.07f,.10f,.17f,.84f);
    roundedStroke(dockX,y,dockW,h,r,1,1,1,1,.14f);
    // LB / RB badges
    roundedRect(dockX+14,y+13,44,34,12,1,1,1,.11f);
    text("LB",dockX+14,y+19,44,micro_.get(),1,1,1,.85f,DWRITE_TEXT_ALIGNMENT_CENTER,22);
    roundedRect(dockX+dockW-58,y+13,44,34,12,1,1,1,.11f);
    text("RB",dockX+dockW-58,y+19,44,micro_.get(),1,1,1,.85f,DWRITE_TEXT_ALIGNMENT_CENTER,22);
    constexpr const char* labels[]={"My games","All games","Search","Settings"};
    constexpr float tabW=152,tabGap=8,tabsStart=dockX+68;
    for(unsigned i=0;i<4;++i) {
        const float tx=tabsStart+i*(tabW+tabGap);
        const bool active=static_cast<unsigned>(ui.tab)==i;
        if(active) {
            roundedRect(tx,y+8,tabW,h-16,22,1,1,1,.95f);
            text(labels[i],tx,y+17,tabW,pill_.get(),.043f,.059f,.102f,1,DWRITE_TEXT_ALIGNMENT_CENTER,26);
        } else {
            text(labels[i],tx,y+17,tabW,pill_.get(),1,1,1,.70f,DWRITE_TEXT_ALIGNMENT_CENTER,26);
        }
    }

    // Bottom-right primary action capsule
    roundedRect(1400,y,444,h,r,.07f,.10f,.17f,.78f);
    roundedStroke(1400,y,444,h,r,1,1,1,1,.12f);
    const char* rightHint=ui.tab==ConsoleTab::settings?"B  Back to Games   ·   Menu  Close"
                                                      :"A  Play   ·   Menu  Settings";
    text(rightHint,1420,y+18,404,pill_.get(),.90f,.94f,1.f,.92f,DWRITE_TEXT_ALIGNMENT_CENTER,26);
}
void Renderer::drawGameTile(const opennow::LibraryItem& game,float x,float y,float w,float h,bool focus,bool featured,bool showOwnedBadge) {
    constexpr float r=22;
    if(focus) {
        // Soft sky-cyan focus halo matching OpenNOW Console Mode (#7FD4FF)
        roundedRect(x-6,y-6,w+12,h+12,r+6,.498f,.831f,1.f,.24f);
        roundedStroke(x-3,y-3,w+6,h+6,r+3,3.5f,.498f,.831f,1.f,1.f);
    }
    roundedRect(x,y,w,h,r,.09f,.12f,.19f,.92f);
    // Use widescreen hero artwork for the 2x1 featured tile when available.
    ID2D1Bitmap1* art=nullptr;
    if(featured&&!game.hero.empty())if(auto it=bitmaps_.find(game.hero);it!=bitmaps_.end())art=it->second.get();
    if(!art&&!game.art.empty())if(auto it=bitmaps_.find(game.art);it!=bitmaps_.end())art=it->second.get();
    if(art) {
        drawBitmapCover(art,x,y,w,h,r,focus?1.f:.86f);
    } else {
        unsigned tone=0;for(unsigned char ch:game.title)tone=tone*31+ch;
        const float tint=(tone%7)*.016f;
        vGradient(x,y,w,h,r,{.14f+tint,.21f,.34f-tint,1},{.07f,.10f,.17f,1});
    }
    // Bottom dark gradient scrim for crisp title legibility over any artwork.
    const float scrimH=featured?175.f:128.f;
    vGradient(x,y+h-scrimH,w,scrimH,r,{.04f,.06f,.11f,0.f},{.04f,.06f,.11f,.94f});
    // Top-left store badge pill
    if(!game.store.empty()) {
        const auto sc=storeColor(game.store);
        const float badgeW=std::min(w-32,std::max(88.f,static_cast<float>(game.store.size())*9.5f+26.f));
        roundedRect(x+14,y+14,badgeW,30,15,sc.r,sc.g,sc.b,.90f);
        roundedStroke(x+14,y+14,badgeW,30,15,1,1,1,1,.18f);
        text(game.store,x+14,y+18,badgeW,micro_.get(),1,1,1,.96f,DWRITE_TEXT_ALIGNMENT_CENTER,22);
    }
    if(showOwnedBadge&&game.owned) {
        roundedRect(x+w-108,y+14,94,30,15,.08f,.25f,.19f,.88f);
        roundedStroke(x+w-108,y+14,94,30,15,1,.431f,.906f,.718f,.60f);
        text("OWNED",x+w-108,y+18,94,micro_.get(),.431f,.906f,.718f,1,DWRITE_TEXT_ALIGNMENT_CENTER,22);
    }
    if(!focus)roundedStroke(x,y,w,h,r,1,1,1,1,.10f);
    if(featured) {
        text(game.title,x+24,y+h-96,w-210,title_.get(),1,1,1,1,DWRITE_TEXT_ALIGNMENT_LEADING,38);
        text(game.store.empty()?"GeForce NOW":game.store+"   ·   Press A to launch",
             x+24,y+h-52,w-210,small_.get(),.80f,.86f,.94f,.85f,DWRITE_TEXT_ALIGNMENT_LEADING,28);
        // OpenNOW Console Mode white pill CTA ("Jump back in!" / "A  Play")
        roundedRect(x+w-170,y+h-76,146,48,24,1,1,1,focus?.98f:.85f);
        text("A   Play",x+w-170,y+h-64,146,pill_.get(),.043f,.059f,.102f,1,DWRITE_TEXT_ALIGNMENT_CENTER,26);
    } else {
        text(game.title,x+16,y+h-46,w-32,caption_.get(),1,1,1,focus?1.f:.92f,DWRITE_TEXT_ALIGNMENT_LEADING,28);
    }
}
void Renderer::drawCatalog(const opennow::Snapshot& v,const UiState& ui) {
    // Main translucent glass container (matching OpenNOW console-home.webp)
    constexpr float trayX=76,trayY=112,trayW=1768,trayH=844,trayR=32;
    roundedRect(trayX,trayY,trayW,trayH,trayR,.055f,.075f,.133f,.74f);
    roundedStroke(trayX,trayY,trayW,trayH,trayR,1,1,1,1,.11f);
    const auto count=static_cast<unsigned>(v.games.size());
    const unsigned sel=count?std::min(ui.selected,count-1):0;
    // Tray header bar: Focused title + Page counter
    if(count) {
        const auto& g=v.games[sel];
        text(g.title,trayX+34,trayY+22,1180,headline_.get(),1,1,1,.98f,DWRITE_TEXT_ALIGNMENT_LEADING,50);
        const std::string meta=(v.catalogLoading?"Loading...   ·   ":"")+
            std::string("Page ")+std::to_string(v.page+1)+"   ·   "+std::to_string(sel+1)+" / "+std::to_string(count);
        text(meta,trayX+1230,trayY+34,504,caption_.get(),.75f,.82f,.92f,.85f,DWRITE_TEXT_ALIGNMENT_TRAILING,30);
    } else {
        const std::string emptyMsg=v.catalogLoading?"Loading catalog..."
            :(v.message.empty()?"No games found in this view.":v.message);
        text(emptyMsg,trayX+34,trayY+360,trayW-68,title_.get(),.80f,.85f,.93f,.85f,DWRITE_TEXT_ALIGNMENT_CENTER,44);
        return;
    }
    // 5-column x 2-row asymmetric grid inside tray (featured 2x1 hero card at index 0 on page 0)
    const bool featured=v.page==0;
    const bool showOwned=ui.tab==ConsoleTab::allGames;
    const unsigned topRow=consoleGrid::firstRow(sel,featured);
    constexpr float padX=34,gridY=trayY+92,gap=22,tileW=322.4f,tileH=348.f;
    for(unsigned vr=0;vr<consoleGrid::visibleRows;++vr) {
        const unsigned row=topRow+vr;
        const unsigned start=consoleGrid::rowStart(row,featured);
        const unsigned len=consoleGrid::rowLength(row,count,featured);
        for(unsigned idx=start;idx<start+len;++idx) {
            const auto cell=consoleGrid::cellOf(idx,featured);
            const float x=trayX+padX+cell.col*(tileW+gap);
            const float y=gridY+vr*(tileH+gap);
            const float w=cell.colSpan==2?(tileW*2+gap):tileW;
            drawGameTile(v.games[idx],x,y,w,tileH,idx==sel,cell.colSpan==2,showOwned);
        }
    }
}
void Renderer::drawSearch(const opennow::Snapshot& v,const UiState& ui) {
    constexpr float trayX=76,trayY=112,trayW=1768,trayH=844,trayR=32;
    roundedRect(trayX,trayY,trayW,trayH,trayR,.055f,.075f,.133f,.78f);
    roundedStroke(trayX,trayY,trayW,trayH,trayR,1,1,1,1,.11f);
    // Search input pill bar
    constexpr float barX=trayX+34,barY=trayY+26,barW=trayW-68,barH=66;
    roundedRect(barX,barY,barW,barH,20,.09f,.13f,.22f,.92f);
    roundedStroke(barX,barY,barW,barH,20,ui.searchOnResults?1.f:2.5f,.498f,.831f,1.f,ui.searchOnResults?.25f:.85f);
    const std::string display=ui.searchInput.empty()?"Type a game title and select GO (or press Y)..."
                                                    :ui.searchInput+(ui.searchOnResults?"":"_");
    text(display,barX+26,barY+16,barW-260,title_.get(),
         ui.searchInput.empty()?.55f:1.f,ui.searchInput.empty()?.62f:1.f,ui.searchInput.empty()?.72f:1.f,1,
         DWRITE_TEXT_ALIGNMENT_LEADING,38);
    const std::string status=v.catalogLoading?"Searching...":(std::to_string(v.games.size())+" results");
    text(status,barX+barW-230,barY+21,206,caption_.get(),.498f,.831f,1.f,.92f,DWRITE_TEXT_ALIGNMENT_TRAILING,28);

    // 4x10 controller on-screen keyboard
    constexpr float kbX=trayX+149,kbY=trayY+114,keyW=138,keyH=62,keyGap=10;
    for(unsigned r=0;r<consoleKeyboard::rows;++r) {
        for(unsigned c=0;c<consoleKeyboard::cols;++c) {
            const float x=kbX+c*(keyW+keyGap),y=kbY+r*(keyH+keyGap);
            const bool focus=!ui.searchOnResults&&ui.keyRow==r&&ui.keyCol==c;
            const char* lbl=consoleKeyboard::label(r,c);
            const bool isGo=std::strcmp(lbl,"GO")==0;
            if(focus) {
                roundedRect(x-3,y-3,keyW+6,keyH+6,17,.498f,.831f,1.f,.30f);
                roundedRect(x,y,keyW,keyH,14,1,1,1,.96f);
                text(lbl,x,y+16,keyW,item_.get(),.043f,.059f,.102f,1,DWRITE_TEXT_ALIGNMENT_CENTER,30);
            } else {
                roundedRect(x,y,keyW,keyH,14,isGo?.14f:.10f,isGo?.32f:.14f,isGo?.48f:.23f,.88f);
                roundedStroke(x,y,keyW,keyH,14,1,1,1,1,isGo?.30f:.10f);
                text(lbl,x,y+16,keyW,item_.get(),1,1,1,.92f,DWRITE_TEXT_ALIGNMENT_CENTER,30);
            }
        }
    }
    // Search results row below keyboard
    const float resY=kbY+consoleKeyboard::rows*(keyH+keyGap)+24;
    text("Results (press Down to browse games)",trayX+34,resY-2,700,caption_.get(),.75f,.82f,.92f,.85f,
         DWRITE_TEXT_ALIGNMENT_LEADING,26);
    const auto count=static_cast<unsigned>(v.games.size());
    if(!count) {
        text(v.searchQuery.empty()?"Search GeForce NOW's full catalog of games.":"No games matched \""+v.searchQuery+"\".",
             trayX+34,resY+130,trayW-68,normal_.get(),.68f,.74f,.84f,.85f,DWRITE_TEXT_ALIGNMENT_CENTER,40);
        return;
    }
    const unsigned sel=std::min(ui.selected,count-1);
    const unsigned row=sel/consoleGrid::columns;
    const unsigned start=row*consoleGrid::columns;
    const unsigned end=std::min(count,start+consoleGrid::columns);
    constexpr float tileW=322.4f,tileH=334.f,gap=22;
    for(unsigned idx=start;idx<end;++idx) {
        const float x=trayX+34+(idx-start)*(tileW+gap);
        drawGameTile(v.games[idx],x,resY+34,tileW,tileH,ui.searchOnResults&&idx==sel,false,true);
    }
}
void Renderer::drawSettings(const opennow::Snapshot& v,unsigned row) {
    constexpr float trayX=76,trayY=112,trayW=1768,trayH=844,trayR=32;
    roundedRect(trayX,trayY,trayW,trayH,trayR,.055f,.075f,.133f,.80f);
    roundedStroke(trayX,trayY,trayW,trayH,trayR,1,1,1,1,.11f);
    // Left pane: Settings rows
    const auto rows=opennow::settingRows(v.preferences,v.limits,v.regions);
    const float listX=trayX+36,listW=1060;
    for(unsigned i=0;i<rows.size();++i) {
        const float y=trayY+34+i*76.f;
        const bool focus=i==row;
        if(focus) {
            roundedRect(listX-4,y-4,listW+8,66,18,.498f,.831f,1.f,.18f);
            roundedStroke(listX,y,listW,58,15,2.f,.498f,.831f,1.f,.92f);
        } else {
            roundedRect(listX,y,listW,58,15,.09f,.12f,.20f,.65f);
            roundedStroke(listX,y,listW,58,15,1,1,1,1,.06f);
        }
        text(rows[i].name,listX+24,y+13,440,item_.get(),1,1,1,focus?1.f:.86f,DWRITE_TEXT_ALIGNMENT_LEADING,32);
        const std::string val=(focus?"<  ":"")+rows[i].value+(focus?"  >":"");
        text(val,listX+470,y+13,listW-496,item_.get(),
             focus?.498f:.85f,focus?.831f:.90f,1.f,focus?1.f:.88f,DWRITE_TEXT_ALIGNMENT_TRAILING,32);
    }
    // Right pane: Contextual Help, Hardware/Plan info & Latency Pipeline Summary
    constexpr float cardX=trayX+1132,cardW=600;
    roundedRect(cardX,trayY+34,cardW,350,24,.08f,.11f,.19f,.82f);
    roundedStroke(cardX,trayY+34,cardW,350,24,1,1,1,1,.10f);
    text("Setting details",cardX+28,trayY+58,cardW-56,title_.get(),.498f,.831f,1.f,1,DWRITE_TEXT_ALIGNMENT_LEADING,36);
    const auto help=v.measuring?"Measuring round-trip ping to every GeForce NOW data center..."
        :opennow::settingHelp(static_cast<opennow::Setting>(row),v.preferences,v.limits);
    text(help,cardX+28,trayY+112,cardW-56,normal_.get(),.90f,.93f,.98f,.92f,DWRITE_TEXT_ALIGNMENT_LEADING,170);
    text("Changes save immediately and apply to the next game you launch (VRR & HUD also toggle live in-game).",
         cardX+28,trayY+296,cardW-56,small_.get(),.65f,.72f,.84f,.85f,DWRITE_TEXT_ALIGNMENT_LEADING,70);

    // Lower-right card: Console & Low-Latency Engine card
    roundedRect(cardX,trayY+408,cardW,398,24,.08f,.11f,.19f,.82f);
    roundedStroke(cardX,trayY+408,cardW,398,24,1,.431f,.906f,.718f,.22f);
    text("Xbox Low-Latency Engine",cardX+28,trayY+432,cardW-56,title_.get(),.431f,.906f,.718f,1,DWRITE_TEXT_ALIGNMENT_LEADING,36);
    std::string sys=opennow::consoleName(v.limits.device.console);
    if(v.limits.plan.loaded) {
        sys+="  ·  "+std::string(v.limits.plan.tier);
        if(v.limits.plan.remainingMinutes>=0)sys+=" ("+std::to_string(v.limits.plan.remainingMinutes/60)+"h left)";
    }
    text(sys,cardX+28,trayY+482,cardW-56,caption_.get(),1,1,1,.92f,DWRITE_TEXT_ALIGNMENT_LEADING,28);
    text("• 250 Hz high-priority controller input thread\n"
         "• Zero-delay SCTP flush + event-driven UDP wake\n"
         "• 1-frame DXGI waitable queue + cached GPU SRVs\n"
         "• Zero-D2D render fast path during gameplay\n"
         "• 10 ms adaptive audio playout + 16 ms XAudio2\n"
         "• 100% spec-compliant video quality preserved",
         cardX+28,trayY+526,cardW-56,small_.get(),.80f,.86f,.94f,.88f,DWRITE_TEXT_ALIGNMENT_LEADING,200);
    roundedRect(cardX+28,trayY+736,cardW-56,48,16,.13f,.20f,.32f,.90f);
    roundedStroke(cardX+28,trayY+736,cardW-56,48,16,1,.498f,.831f,1.f,.40f);
    text(v.measuring?"Measuring Data Centers...":"Press X  ·  Measure Data Center Latency",
         cardX+28,trayY+748,cardW-56,pill_.get(),.85f,.94f,1.f,1,DWRITE_TEXT_ALIGNMENT_CENTER,26);
}
void Renderer::drawDetailsModal(const opennow::Snapshot& v,unsigned selected) {
    if(selected>=v.games.size())return;
    const auto& game=v.games[selected];
    rectangle(0,0,W,H,.02f,.03f,.06f,.72f);
    constexpr float mx=400,my=180,mw=1120,mh=720,r=32;
    roundedRect(mx,my,mw,mh,r,.07f,.10f,.17f,.96f);
    roundedStroke(mx,my,mw,mh,r,1.5f,.498f,.831f,1.f,.35f);
    // Hero banner top half
    ID2D1Bitmap1* art=nullptr;
    if(!game.hero.empty())if(auto it=bitmaps_.find(game.hero);it!=bitmaps_.end())art=it->second.get();
    if(!art&&!game.art.empty())if(auto it=bitmaps_.find(game.art);it!=bitmaps_.end())art=it->second.get();
    if(art)drawBitmapCover(art,mx+2,my+2,mw-4,390,r-2,.95f);
    else vGradient(mx+2,my+2,mw-4,390,r-2,{.14f,.24f,.38f,1},{.07f,.10f,.17f,1});
    vGradient(mx+2,my+180,mw-4,216,0,{.07f,.10f,.17f,0},{.07f,.10f,.17f,1});
    text(game.title,mx+44,my+320,mw-88,large_.get(),1,1,1,1,DWRITE_TEXT_ALIGNMENT_LEADING,64);
    const auto sc=storeColor(game.store);
    roundedRect(mx+44,my+408,180,38,19,sc.r,sc.g,sc.b,.95f);
    text(game.store.empty()?"GeForce NOW":game.store,mx+44,my+415,180,pill_.get(),1,1,1,1,DWRITE_TEXT_ALIGNMENT_CENTER,26);
    if(game.owned) {
        roundedRect(mx+238,my+408,150,38,19,.08f,.25f,.19f,.95f);
        text("In My Library",mx+238,my+415,150,pill_.get(),.431f,.906f,.718f,1,DWRITE_TEXT_ALIGNMENT_CENTER,26);
    }
    auto profile=v.preferences;opennow::constrain(profile,v.limits);
    std::string spec="Stream Profile:  "+std::to_string(profile.height)+"p  ·  "+std::to_string(profile.fps)+" FPS  ·  "+
        (opennow::usesHevc(profile)?"HEVC":"H.264")+"  ·  "+std::to_string(profile.mbps)+" Mb/s  ·  "+activeRegionLabel(v);
    if(profile.sync==opennow::SyncMode::vsync120)spec+="  ·  120 Hz VSync";
    else if(profile.sync==opennow::SyncMode::vrr&&tearingSupported_)spec+="  ·  VRR / Uncapped";
    text(spec,mx+44,my+478,mw-88,normal_.get(),.80f,.86f,.94f,.92f,DWRITE_TEXT_ALIGNMENT_LEADING,44);
    text("Press View + Menu together anytime while playing to open the Quick Latency Overlay.",
         mx+44,my+534,mw-88,small_.get(),.62f,.70f,.82f,.85f,DWRITE_TEXT_ALIGNMENT_LEADING,36);
    // Action buttons
    roundedRect(mx+44,my+616,280,62,31,1,1,1,.98f);
    text("A   Play Now",mx+44,my+633,280,item_.get(),.043f,.059f,.102f,1,DWRITE_TEXT_ALIGNMENT_CENTER,32);
    roundedRect(mx+346,my+616,220,62,31,1,1,1,.12f);
    roundedStroke(mx+346,my+616,220,62,31,1,1,1,1,.20f);
    text("B   Close",mx+346,my+633,220,item_.get(),1,1,1,.92f,DWRITE_TEXT_ALIGNMENT_CENTER,32);
}
void Renderer::drawAccountModal(const opennow::Snapshot& v) {
    rectangle(0,0,W,H,.02f,.03f,.06f,.72f);
    constexpr float mx=610,my=330,mw=700,mh=400,r=30;
    roundedRect(mx,my,mw,mh,r,.07f,.10f,.17f,.96f);
    roundedStroke(mx,my,mw,mh,r,1.5f,.498f,.831f,1.f,.35f);
    text("Account",mx+44,my+42,mw-88,headline_.get(),1,1,1,1,DWRITE_TEXT_ALIGNMENT_LEADING,50);
    std::string plan=v.limits.plan.loaded?std::string("GeForce NOW ")+v.limits.plan.tier+" membership":"Signed in to GeForce NOW";
    if(v.limits.plan.loaded&&v.limits.plan.remainingMinutes>=0)
        plan+="   ·   "+std::to_string(v.limits.plan.remainingMinutes/60)+" hours remaining";
    text(plan,mx+44,my+120,mw-88,normal_.get(),.80f,.86f,.94f,.92f,DWRITE_TEXT_ALIGNMENT_LEADING,60);
    text("Sign out of this Xbox? Your saved stream settings will be kept.",
         mx+44,my+204,mw-88,small_.get(),.68f,.74f,.85f,.88f,DWRITE_TEXT_ALIGNMENT_LEADING,56);
    roundedRect(mx+44,my+296,260,60,30,.85f,.26f,.28f,.95f);
    text("A   Sign Out",mx+44,my+312,260,item_.get(),1,1,1,1,DWRITE_TEXT_ALIGNMENT_CENTER,32);
    roundedRect(mx+326,my+296,220,60,30,1,1,1,.12f);
    text("B   Cancel",mx+326,my+312,220,item_.get(),1,1,1,.92f,DWRITE_TEXT_ALIGNMENT_CENTER,32);
}
void Renderer::drawStatsHud(const opennow::Snapshot& v) {
    if(v.stats.empty())return;
    const bool warn=v.rttMs>45;
    roundedRect(36,28,1540,46,16,.043f,.059f,.102f,.76f);
    roundedStroke(36,28,1540,46,16,1,warn?1.f:.431f,warn?.82f:.906f,warn?.40f:.718f,.45f);
    text(v.stats,56,37,1500,pill_.get(),warn?1.f:.431f,warn?.85f:.94f,warn?.50f:.78f,1,DWRITE_TEXT_ALIGNMENT_LEADING,28);
}
void Renderer::drawQuickOverlay(const opennow::Snapshot& v,unsigned quickRow) {
    rectangle(0,0,W,H,.02f,.03f,.06f,.42f);
    constexpr float px=1360,py=64,pw=500,ph=952,r=30;
    roundedRect(px,py,pw,ph,r,.055f,.075f,.133f,.92f);
    roundedStroke(px,py,pw,ph,r,1.5f,.498f,.831f,1.f,.32f);
    text("Quick Menu",px+32,py+32,pw-64,headline_.get(),1,1,1,1,DWRITE_TEXT_ALIGNMENT_LEADING,48);
    text(v.title,px+32,py+88,pw-64,caption_.get(),.498f,.831f,1.f,.92f,DWRITE_TEXT_ALIGNMENT_LEADING,28);

    // Live Latency Telemetry Cards (2x2 grid)
    const unsigned pipeUs=v.queueUs+v.decodeUs+v.renderUs;
    struct Metric { const char* label; std::string val; bool good; };
    const Metric metrics[]={
        {"Network RTT",v.rttMs?std::to_string(v.rttMs)+" ms":"--",v.rttMs<35},
        {"Client Pipeline",pipeUs?formatMs(pipeUs):"--",pipeUs<14000},
        {"Decode / Queue",v.decodeUs?formatMs(v.decodeUs)+" / "+formatMs(v.queueUs):"--",v.decodeUs<8000},
        {"Render / Present",v.renderUs?formatMs(v.renderUs):"--",v.renderUs<10000},
    };
    for(unsigned i=0;i<4;++i) {
        const float cx=px+32+(i%2)*224,cy=py+144+(i/2)*112;
        roundedRect(cx,cy,212,96,18,.09f,.13f,.22f,.88f);
        roundedStroke(cx,cy,212,96,18,1,1,1,1,.08f);
        text(metrics[i].label,cx+16,cy+14,180,micro_.get(),.68f,.75f,.86f,.90f,DWRITE_TEXT_ALIGNMENT_LEADING,22);
        text(metrics[i].val,cx+16,cy+44,180,item_.get(),
             metrics[i].good?.431f:1.f,metrics[i].good?.906f:.82f,metrics[i].good?.718f:.40f,1,
             DWRITE_TEXT_ALIGNMENT_LEADING,34);
    }
    if(!v.stats.empty())
        text(v.stats,px+32,py+382,pw-64,small_.get(),.72f,.78f,.88f,.85f,DWRITE_TEXT_ALIGNMENT_LEADING,80);

    // Quick Action List
    const char* syncShort=v.preferences.sync==opennow::SyncMode::vsync120?"120 Hz VSync"
        :v.preferences.sync==opennow::SyncMode::vrr?"VRR / Uncapped":"VSync (Tear-Free)";
    const std::string actions[]={
        "Resume Game",
        std::string("Performance HUD:  ")+(v.preferences.stats?"On":"Off"),
        std::string("Sync:  ")+syncShort,
        "End Game & Return to Library"
    };
    for(unsigned i=0;i<4;++i) {
        const float ay=py+490+i*82.f;
        const bool focus=i==quickRow;
        const bool danger=i==3;
        if(focus) {
            roundedRect(px+28,ay,pw-56,66,20,danger?.86f:1.f,danger?.26f:1.f,danger?.28f:1.f,.96f);
            text(actions[i],px+48,ay+18,pw-96,item_.get(),
                 danger?1.f:.043f,danger?1.f:.059f,danger?1.f:.102f,1,DWRITE_TEXT_ALIGNMENT_LEADING,32);
        } else {
            roundedRect(px+28,ay,pw-56,66,20,.10f,.14f,.23f,.82f);
            roundedStroke(px+28,ay,pw-56,66,20,1,1,1,1,.10f);
            text(actions[i],px+48,ay+18,pw-96,item_.get(),danger?1.f:.92f,danger?.62f:.95f,danger?.62f:1.f,.92f,
                 DWRITE_TEXT_ALIGNMENT_LEADING,32);
        }
    }
    text("A  Select    ·    B  Resume    ·    Hold View+Menu  Instant Exit",
         px+32,py+892,pw-64,micro_.get(),.65f,.72f,.84f,.85f,DWRITE_TEXT_ALIGNMENT_CENTER,24);
}
void Renderer::drawInterface(const opennow::Snapshot& v,const UiState& ui) {
    using opennow::Screen;
    if(v.screen==Screen::streaming) {
        if(v.preferences.stats)drawStatsHud(v);
        if(!v.inputReady) {
            roundedRect(36,84,340,42,14,.043f,.059f,.102f,.80f);
            text("Connecting controller...",54,93,310,pill_.get(),1,.85f,.40f,1,DWRITE_TEXT_ALIGNMENT_LEADING,26);
        }
        if(ui.quickOverlayOpen)drawQuickOverlay(v,ui.quickRow);
        return;
    }
    drawBackdrop(v,ui);
    if(v.screen==Screen::library) {
        drawTopHud(v,ui);
        if(ui.tab==ConsoleTab::settings)drawSettings(v,ui.settingRow);
        else if(ui.tab==ConsoleTab::search)drawSearch(v,ui);
        else drawCatalog(v,ui);
        drawBottomDock(v,ui);
        if(ui.detailsOpen)drawDetailsModal(v,ui.selected);
        else if(ui.accountOpen)drawAccountModal(v);
        return;
    }
    // Sign-In, Launching, Error, Starting screens in Nocturne Dark Glass style
    constexpr float cardX=120,cardY=120,cardW=1680,cardH=840,r=36;
    roundedRect(cardX,cardY,cardW,cardH,r,.055f,.075f,.133f,.82f);
    roundedStroke(cardX,cardY,cardW,cardH,r,1,1,1,1,.12f);
    roundedRect(cardX+56,cardY+48,180,38,19,.498f,.831f,1.f,.18f);
    text("OpenNOW Xbox",cardX+56,cardY+55,180,pill_.get(),.75f,.92f,1.f,1,DWRITE_TEXT_ALIGNMENT_CENTER,26);
    const char* help="";
    switch(v.screen) {
    case Screen::signIn:
        text("Sign in to GeForce NOW",cardX+56,cardY+116,920,large_.get(),1,1,1,1,DWRITE_TEXT_ALIGNMENT_LEADING,68);
        text(v.message,cardX+56,cardY+200,880,normal_.get(),.80f,.86f,.94f,.90f,DWRITE_TEXT_ALIGNMENT_LEADING,90);
        if(!v.code.empty()) {
            text("Visit on your phone or browser",cardX+56,cardY+328,880,small_.get(),.62f,.70f,.82f,1,DWRITE_TEXT_ALIGNMENT_LEADING,30);
            text(v.url,cardX+56,cardY+364,900,title_.get(),1,1,1,1,DWRITE_TEXT_ALIGNMENT_LEADING,42);
            text("Enter code",cardX+56,cardY+446,880,small_.get(),.62f,.70f,.82f,1,DWRITE_TEXT_ALIGNMENT_LEADING,30);
            roundedRect(cardX+56,cardY+486,420,96,24,.09f,.14f,.24f,.95f);
            roundedStroke(cardX+56,cardY+486,420,96,24,2,.431f,.906f,.718f,.70f);
            text(v.code,cardX+56,cardY+504,420,large_.get(),.431f,.906f,.718f,1,DWRITE_TEXT_ALIGNMENT_CENTER,64);
            text("Code expires in "+std::to_string(v.expiresIn)+" s",cardX+56,cardY+608,420,small_.get(),.65f,.72f,.84f,1,DWRITE_TEXT_ALIGNMENT_LEADING,30);
            qr(v.qrUrl,cardX+1040,cardY+140,540);
        } else {
            roundedRect(cardX+56,cardY+340,280,66,33,1,1,1,.98f);
            text("A   Sign In",cardX+56,cardY+358,280,item_.get(),.043f,.059f,.102f,1,DWRITE_TEXT_ALIGNMENT_CENTER,32);
            help="A  Sign in";
        }
        break;
    case Screen::launching:
        text(v.title.empty()?"Launching game":v.title,cardX+56,cardY+260,cardW-112,large_.get(),1,1,1,1,DWRITE_TEXT_ALIGNMENT_LEADING,70);
        text(v.message,cardX+56,cardY+356,cardW-112,title_.get(),.498f,.831f,1.f,.94f,DWRITE_TEXT_ALIGNMENT_LEADING,48);
        roundedRect(cardX+56,cardY+446,680,10,5,1,1,1,.14f);
        roundedRect(cardX+56,cardY+446,340,10,5,.498f,.831f,1.f,.92f);
        help="B  Cancel";
        break;
    case Screen::error:
        text("Something went wrong",cardX+56,cardY+260,cardW-112,large_.get(),1,.54f,.50f,1,DWRITE_TEXT_ALIGNMENT_LEADING,70);
        text(v.message,cardX+56,cardY+356,cardW-112,normal_.get(),.86f,.90f,.96f,.92f,DWRITE_TEXT_ALIGNMENT_LEADING,160);
        help="B  Back";
        break;
    default:
        text(v.message.empty()?"Starting OpenNOW...":v.message,cardX+56,cardY+340,cardW-112,headline_.get(),.90f,.94f,1.f,1,
             DWRITE_TEXT_ALIGNMENT_LEADING,64);
        break;
    }
    text(help,cardX+56,cardY+cardH-74,600,item_.get(),.80f,.86f,.94f,.90f,DWRITE_TEXT_ALIGNMENT_LEADING,32);
    text("In-game: View + Menu for Quick Latency Overlay (hold to exit)",
         cardX+760,cardY+cardH-70,cardW-816,small_.get(),.58f,.66f,.78f,.85f,DWRITE_TEXT_ALIGNMENT_TRAILING,30);
}
void Renderer::trim() noexcept {if(auto d=device_.try_as<IDXGIDevice3>())d->Trim();}
