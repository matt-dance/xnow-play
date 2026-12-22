// SPDX-License-Identifier: GPL-3.0-or-later
#include "renderer.hpp"
#include "platform.h"
#include "vendor/qrcodegen.h"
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
}
using winrt::check_hresult;using winrt::com_ptr;
namespace {
constexpr float H=1080; // interface grid height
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
    com_ptr<ID2D1Factory1> factory;D2D1_FACTORY_OPTIONS options{};
    check_hresult(D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED,__uuidof(ID2D1Factory1),&options,factory.put_void()));
    com_ptr<ID2D1Device> d2dDevice;check_hresult(factory->CreateDevice(device_.as<IDXGIDevice>().get(),d2dDevice.put()));
    check_hresult(d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE,d2d_.put()));
    const D2D1_COLOR_F white{1,1,1,1};check_hresult(d2d_->CreateSolidColorBrush(&white,nullptr,brush_.put()));
    d2d_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    check_hresult(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,__uuidof(IDWriteFactory),reinterpret_cast<IUnknown**>(write_.put())));
    large_=format(52,true);normal_=format(30);small_=format(22);item_=format(30);
    check_hresult(item_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP)); // long titles are clipped, never cut mid-character
}
Renderer::~Renderer() {av_frame_free(&current_);}
com_ptr<IDWriteTextFormat> Renderer::format(float size,bool bold) {
    com_ptr<IDWriteTextFormat> f;
    check_hresult(write_->CreateTextFormat(L"Segoe UI",nullptr,bold?DWRITE_FONT_WEIGHT_SEMI_BOLD:DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_FONT_STYLE_NORMAL,DWRITE_FONT_STRETCH_NORMAL,size,L"en-US",f.put()));
    return f;
}
void Renderer::attach(IUnknown* window,unsigned width,unsigned height) {
    width_=static_cast<float>(width);height_=static_cast<float>(height);
    const auto dxgi=device_.as<IDXGIDevice1>();com_ptr<IDXGIAdapter> adapter;com_ptr<IDXGIFactory2> factory;
    check_hresult(dxgi->GetAdapter(adapter.put()));check_hresult(adapter->GetParent(__uuidof(IDXGIFactory2),factory.put_void()));
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width=width;desc.Height=height;desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;desc.SampleDesc.Count=1;
    desc.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;desc.BufferCount=3;desc.Scaling=DXGI_SCALING_STRETCH;
    desc.SwapEffect=DXGI_SWAP_EFFECT_FLIP_DISCARD;desc.AlphaMode=DXGI_ALPHA_MODE_IGNORE;
    check_hresult(factory->CreateSwapChainForCoreWindow(device_.get(),window,&desc,nullptr,swapChain_.put()));
    check_hresult(dxgi->SetMaximumFrameLatency(1));
    com_ptr<ID3D11Texture2D> back;check_hresult(swapChain_->GetBuffer(0,__uuidof(ID3D11Texture2D),back.put_void()));
    check_hresult(device_->CreateRenderTargetView(back.get(),nullptr,target_.put()));
    const D2D1_BITMAP_PROPERTIES1 properties{{DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_IGNORE},96,96,
        D2D1_BITMAP_OPTIONS_TARGET|D2D1_BITMAP_OPTIONS_CANNOT_DRAW,nullptr};
    check_hresult(d2d_->CreateBitmapFromDxgiSurface(back.as<IDXGISurface>().get(),&properties,canvas_.put()));
}
bool Renderer::draw(const opennow::Snapshot& view,unsigned selected,const SettingsPage& settings,VideoDecoder& decoder) {
    const bool streaming=view.screen==opennow::Screen::streaming;
    const float background[4]={streaming?0.f:.055f,streaming?0.f:.06f,streaming?0.f:.075f,1};
    auto* target=target_.get();
    context_->OMSetRenderTargets(1,&target,nullptr);context_->ClearRenderTargetView(target,background);
    bool fresh=false;
    if(streaming)fresh=drawVideo(decoder);else av_frame_free(&current_);
    context_->OMSetRenderTargets(0,nullptr,nullptr);
    d2d_->SetTarget(canvas_.get());d2d_->BeginDraw();
    d2d_->SetTransform(D2D1_MATRIX_3X2_F{{{width_/1920,0,0,height_/H,0,0}}});
    drawInterface(view,selected,settings);
    const HRESULT drawn=d2d_->EndDraw();d2d_->SetTarget(nullptr);
    check_hresult(drawn);check_hresult(swapChain_->Present(1,0));
    return fresh;
}
bool Renderer::drawVideo(VideoDecoder& decoder) {
    AVFrame* next=decoder.take();const bool fresh=next!=nullptr;
    if(next){std::swap(current_,next);av_frame_free(&next);}
    if(!current_)return false;
    auto* texture=reinterpret_cast<ID3D11Texture2D*>(current_->data[0]);
    D3D11_TEXTURE2D_DESC surface{};texture->GetDesc(&surface);
    const bool ten=surface.Format==DXGI_FORMAT_P010;
    D3D11_SHADER_RESOURCE_VIEW_DESC view{};view.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
    view.Texture2DArray.MipLevels=1;view.Texture2DArray.ArraySize=1;
    view.Texture2DArray.FirstArraySlice=static_cast<UINT>(reinterpret_cast<std::uintptr_t>(current_->data[1]));
    com_ptr<ID3D11ShaderResourceView> planes[2];
    view.Format=ten?DXGI_FORMAT_R16_UNORM:DXGI_FORMAT_R8_UNORM;HRESULT hr=device_->CreateShaderResourceView(texture,&view,planes[0].put());
    view.Format=ten?DXGI_FORMAT_R16G16_UNORM:DXGI_FORMAT_R8G8_UNORM;
    if(SUCCEEDED(hr))hr=device_->CreateShaderResourceView(texture,&view,planes[1].put());
    if(FAILED(hr)) {
        if(!viewFailed_){viewFailed_=true;char note[96];std::snprintf(note,sizeof(note),"RENDER cannot sample decoder surface hr=0x%08lx format=%d",static_cast<unsigned long>(hr),surface.Format);opennow_media_note(note);}
        return false;
    }
    const auto constants=conversion(*current_,surface);context_->UpdateSubresource(constants_.get(),0,nullptr,&constants,0,0);
    const float scale=std::min(width_/current_->width,height_/current_->height),w=current_->width*scale,h=current_->height*scale;
    const D3D11_VIEWPORT viewport{(width_-w)/2,(height_-h)/2,w,h,0,1};
    ID3D11ShaderResourceView* resources[]={planes[0].get(),planes[1].get()};auto* buffer=constants_.get();auto* sampler=sampler_.get();
    // Direct2D shares this context and leaves its own state behind, so set everything.
    context_->RSSetViewports(1,&viewport);context_->RSSetState(nullptr);context_->OMSetBlendState(nullptr,nullptr,0xffffffff);
    context_->OMSetDepthStencilState(nullptr,0);context_->IASetInputLayout(nullptr);context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(vertex_.get(),nullptr,0);context_->VSSetConstantBuffers(0,1,&buffer);
    context_->GSSetShader(nullptr,nullptr,0);context_->HSSetShader(nullptr,nullptr,0);context_->DSSetShader(nullptr,nullptr,0);
    context_->PSSetShader(pixel_.get(),nullptr,0);context_->PSSetConstantBuffers(0,1,&buffer);
    context_->PSSetShaderResources(0,2,resources);context_->PSSetSamplers(0,1,&sampler);
    context_->Draw(3,0);
    ID3D11ShaderResourceView* none[2]{};context_->PSSetShaderResources(0,2,none); // the decoder writes these next
    return fresh;
}
void Renderer::text(std::string_view value,float x,float y,float width,IDWriteTextFormat* f,float r,float g,float b,float a) {
    if(value.empty())return;
    const auto wide=winrt::to_hstring(value);
    brush_->SetColor(D2D1_COLOR_F{r,g,b,a});
    d2d_->DrawText(wide.c_str(),wide.size(),f,D2D1_RECT_F{x,y,x+width,H},brush_.get(),D2D1_DRAW_TEXT_OPTIONS_CLIP,DWRITE_MEASURING_MODE_NATURAL);
}
void Renderer::rectangle(float x,float y,float w,float h,float r,float g,float b,float a) {
    brush_->SetColor(D2D1_COLOR_F{r,g,b,a});d2d_->FillRectangle(D2D1_RECT_F{x,y,x+w,y+h},brush_.get());
}
void Renderer::qr(const std::string& value,float x,float y,float size) {
    std::vector<std::uint8_t> code(qrcodegen_BUFFER_LEN_MAX),scratch(qrcodegen_BUFFER_LEN_MAX);
    if(value.empty()||!qrcodegen_encodeText(value.c_str(),scratch.data(),code.data(),qrcodegen_Ecc_MEDIUM,1,40,qrcodegen_Mask_AUTO,true))return;
    const int n=qrcodegen_getSize(code.data());const float cell=std::floor(size/(n+8)),edge=cell*(n+8);
    rectangle(x,y,edge,edge,1,1,1);
    for(int j=0;j<n;++j)for(int i=0;i<n;++i)if(qrcodegen_getModule(code.data(),i,j))rectangle(x+(i+4)*cell,y+(j+4)*cell,cell,cell,0,0,0);
}
void Renderer::drawSettings(const opennow::Snapshot& v,unsigned row) {
    text("Settings",96,64,1200,large_.get(),1,1,1);
    std::string plan=opennow::consoleName(v.limits.device.console);
    if(v.limits.plan.loaded) {
        plan+=std::string("     ")+v.limits.plan.tier+" plan";
        if(v.limits.plan.remainingMinutes>=0)plan+=", "+std::to_string(v.limits.plan.remainingMinutes/60)+" h left";
    }
    text(plan,960,84,864,small_.get(),.6f,.63f,.7f);
    const auto rows=opennow::settingRows(v.preferences,v.limits,v.regions);
    for(unsigned i=0;i<rows.size();++i) {
        const float y=180+i*74.f;
        if(i==row)rectangle(80,y-8,1744,62,.2f,.45f,.12f);
        text(rows[i].name,104,y,600,item_.get(),1,1,1);
        text((i==row?"<  ":"")+rows[i].value+(i==row?"  >":""),760,y,1040,item_.get(),i==row?1.f:.8f,1,i==row?1.f:.8f);
    }
    const auto help=v.measuring?"Measuring the delay to each data center...":opennow::settingHelp(static_cast<opennow::Setting>(row),v.preferences,v.limits);
    text(help,104,872,1700,small_.get(),.85f,.87f,.9f);
    text("Changes are saved now and used by the next game you start.",104,908,1700,small_.get(),.6f,.63f,.7f);
    text("Left / Right  Change     X  Measure data centers     B  Done",96,980,1700,normal_.get(),.6f,.63f,.7f);
}
void Renderer::drawInterface(const opennow::Snapshot& v,unsigned selected,const SettingsPage& settings) {
    using opennow::Screen;
    if(v.screen==Screen::library&&settings.open){drawSettings(v,settings.row);return;}
    if(v.screen==Screen::streaming) {
        if(v.preferences.stats){rectangle(48,32,1500,38,0,0,0,.55f);text(v.stats,60,34,1480,small_.get(),.8f,1,.8f);}
        if(!v.inputReady)text("Connecting controller...",60,76,800,small_.get(),1,.85f,.4f);
        return;
    }
    text("OpenNOW Xbox test",96,64,1200,large_.get(),1,1,1);
    const char* help="";
    switch(v.screen) {
    case Screen::signIn:
        text(v.message,96,190,900,normal_.get(),.85f,.87f,.9f);
        if(!v.code.empty()) {
            text("Go to",96,330,900,normal_.get(),.6f,.63f,.7f);text(v.url,96,372,980,normal_.get(),1,1,1);
            text("and enter",96,450,900,normal_.get(),.6f,.63f,.7f);text(v.code,96,492,900,large_.get(),.46f,.9f,.3f);
            text("Code expires in "+std::to_string(v.expiresIn)+" s",96,600,900,small_.get(),.6f,.63f,.7f);
            qr(v.qrUrl,1180,230,600);
        } else help="A  Sign in";
        break;
    case Screen::library:
        text(v.message,96,190,1500,normal_.get(),.85f,.87f,.9f);
        // Two columns of 12; a page can hold up to 60 store versions, so follow the selection.
        for(unsigned first=selected/24*24,i=first;i<v.games.size()&&i<first+24;++i) {
            const unsigned slot=i-first;const float x=96+(slot/12)*880.f,y=170+(slot%12)*64.f;
            if(i==selected)rectangle(x-16,y-6,860,58,.2f,.45f,.12f);
            text(v.games[i].title,x,y,640,item_.get(),1,1,1);
            text(v.games[i].store,x+660,y+6,180,small_.get(),.65f,.68f,.75f);
        }
        text(std::to_string(v.games.empty()?0:selected+1)+" / "+std::to_string(v.games.size()),1500,56,340,small_.get(),.6f,.63f,.7f);
        text("Page "+std::to_string(v.page+1)+(v.hasNext?"  (more: RB)":""),1500,84,340,small_.get(),.6f,.63f,.7f);
        help="A  Play     Menu  Settings     LB / RB  Page     Hold View  Sign out";break;
    case Screen::launching:
        text(v.title,96,300,1700,large_.get(),1,1,1);text(v.message,96,390,1700,normal_.get(),.85f,.87f,.9f);help="B  Cancel";break;
    case Screen::error:
        text("Something went wrong",96,300,1700,large_.get(),1,.55f,.45f);text(v.message,96,390,1700,normal_.get(),.85f,.87f,.9f);help="B  Back";break;
    default:text(v.message.empty()?"Starting...":v.message,96,300,1700,normal_.get(),.85f,.87f,.9f);break;
    }
    text(help,96,980,1700,normal_.get(),.6f,.63f,.7f);
    text("To leave a game: hold View + Menu",1300,984,560,small_.get(),.45f,.48f,.55f);
}
void Renderer::trim() noexcept {if(auto d=device_.try_as<IDXGIDevice3>())d->Trim();}
