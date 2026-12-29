// SPDX-License-Identifier: GPL-3.0-or-later
// Draws every screen of the Xbox interface on a PC with made-up games and saves them as PNG, to look at in CI:
// ui-shots <directory>. Fails when a screen cannot be drawn.
#include "../xbox/interface.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <d3d11.h>
#include <filesystem>
#include <iterator>
#include <wincodec.h>
using winrt::check_hresult;using winrt::com_ptr;
using namespace opennow;
namespace {
constexpr UINT W=1920,H=1080;
struct Canvas {
    com_ptr<ID3D11Device> device;com_ptr<ID3D11DeviceContext> context;com_ptr<ID3D11Texture2D> picture,readable;
    com_ptr<ID2D1DeviceContext> d2d;com_ptr<IDWriteFactory> write;com_ptr<IWICImagingFactory> images;
    std::filesystem::path folder;
    explicit Canvas(std::filesystem::path to):folder(std::move(to)) {
        check_hresult(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,nullptr,0,D3D11_SDK_VERSION,device.put(),nullptr,context.put()));
        D3D11_TEXTURE2D_DESC desc{W,H,1,1,DXGI_FORMAT_B8G8R8A8_UNORM,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE,0,0};
        check_hresult(device->CreateTexture2D(&desc,nullptr,picture.put()));
        desc.Usage=D3D11_USAGE_STAGING;desc.BindFlags=0;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;check_hresult(device->CreateTexture2D(&desc,nullptr,readable.put()));
        com_ptr<ID2D1Factory1> factory;D2D1_FACTORY_OPTIONS options{};
        check_hresult(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,__uuidof(ID2D1Factory1),&options,factory.put_void()));
        com_ptr<ID2D1Device> own;check_hresult(factory->CreateDevice(device.as<IDXGIDevice>().get(),own.put()));
        check_hresult(own->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE,d2d.put()));
        const D2D1_BITMAP_PROPERTIES1 how{{DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_IGNORE},96,96,D2D1_BITMAP_OPTIONS_TARGET|D2D1_BITMAP_OPTIONS_CANNOT_DRAW,nullptr};
        com_ptr<ID2D1Bitmap1> target;check_hresult(d2d->CreateBitmapFromDxgiSurface(picture.as<IDXGISurface>().get(),&how,target.put()));d2d->SetTarget(target.get());
        check_hresult(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,__uuidof(IDWriteFactory),reinterpret_cast<IUnknown**>(write.put())));
        check_hresult(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,__uuidof(IWICImagingFactory),images.put_void()));
    }
    com_ptr<ID2D1Bitmap1> art(unsigned seed,bool hero) {
        const unsigned w=hero?960:480,h=hero?540:679;std::vector<std::uint8_t> p(w*h*4);
        for(unsigned y=0;y<h;++y)for(unsigned x=0;x<w;++x) {
            const float u=static_cast<float>(x)/w,v=static_cast<float>(y)/h,ring=std::sin((std::hypot(u-.6f,v-.35f)*9+seed)*2);
            const auto part=[&](float phase){return static_cast<std::uint8_t>(std::fmin(255.f,std::fmax(0.f,(.45f+.35f*std::sin(seed*1.7f+phase+u*1.5f+v)+.12f*ring)*255*(1.15f-v*.5f))));};
            auto* at=&p[(y*w+x)*4];at[0]=part(4);at[1]=part(2);at[2]=part(0);at[3]=255;
            // A line close to the edge shows at a glance when a screen cuts artwork off.
            const unsigned edge=std::min({x,y,w-1-x,h-1-y});if(edge>=12&&edge<18)at[0]=at[1]=at[2]=235;
        }
        const D2D1_BITMAP_PROPERTIES1 how{{DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED},96,96,D2D1_BITMAP_OPTIONS_NONE,nullptr};
        com_ptr<ID2D1Bitmap1> bitmap;check_hresult(d2d->CreateBitmap({w,h},p.data(),w*4,&how,bitmap.put()));return bitmap;
    }
    void shot(const char* name,const Snapshot& view,const UiState& ui,bool artwork=true) {
        Interface screen(d2d.get(),write.get());std::uint64_t now=10000000;
        // Starting, ending and failing keep the picture of the game that was chosen in the library.
        const bool chosen=view.screen==Screen::launching||view.screen==Screen::ending||view.screen==Screen::error;
        auto before=view;before.screen=Screen::library;
        for(int frame=0;frame<(chosen?100:50);++frame,now+=16667) { // long enough for every movement to finish
            const auto& shown=chosen&&frame<50?before:view;
            if(frame==1&&artwork) {
                const auto wanted=screen.artwork(shown,ui);unsigned seed=0;
                for(const auto& url:wanted)if(++seed%7!=0)screen.addArt(url,art(static_cast<unsigned>(std::hash<std::string>{}(url)%97),url.find("hero")!=std::string::npos),wanted);
            }
            d2d->BeginDraw();
            const D2D1_COLOR_F game{.23f,.33f,.27f,1};d2d->Clear(&game);
            screen.draw(shown,ui,now);check_hresult(d2d->EndDraw());
        }
        save(name);
    }
    void save(const char* name) {
        context->CopyResource(readable.get(),picture.get());D3D11_MAPPED_SUBRESOURCE map{};check_hresult(context->Map(readable.get(),0,D3D11_MAP_READ,0,&map));
        com_ptr<IWICStream> stream;check_hresult(images->CreateStream(stream.put()));
        check_hresult(stream->InitializeFromFilename((folder/(std::string(name)+".png")).c_str(),GENERIC_WRITE));
        com_ptr<IWICBitmapEncoder> encoder;check_hresult(images->CreateEncoder(GUID_ContainerFormatPng,nullptr,encoder.put()));check_hresult(encoder->Initialize(stream.get(),WICBitmapEncoderNoCache));
        com_ptr<IWICBitmapFrameEncode> frame;check_hresult(encoder->CreateNewFrame(frame.put(),nullptr));check_hresult(frame->Initialize(nullptr));check_hresult(frame->SetSize(W,H));
        std::vector<std::uint8_t> rows(W*H*3);
        for(UINT y=0;y<H;++y)for(UINT x=0;x<W;++x)for(UINT c=0;c<3;++c)rows[(y*W+x)*3+c]=static_cast<const std::uint8_t*>(map.pData)[y*map.RowPitch+x*4+c];
        context->Unmap(readable.get(),0);
        WICPixelFormatGUID format=GUID_WICPixelFormat24bppBGR;check_hresult(frame->SetPixelFormat(&format));
        check_hresult(frame->WritePixels(H,W*3,static_cast<UINT>(rows.size()),rows.data()));check_hresult(frame->Commit());check_hresult(encoder->Commit());
        std::printf("%s\n",name);
    }
};
Snapshot library() {
    Snapshot v;v.screen=Screen::library;v.signedIn=v.hasNext=true;
    v.preferences.height=1440;v.preferences.fps=120;v.preferences.mbps=75;v.preferences.sync=SyncMode::vsync120;
    v.limits.device.console=Console::seriesS;v.limits.plan.loaded=true;std::snprintf(v.limits.plan.tier,sizeof(v.limits.plan.tier),"ULTIMATE");v.limits.plan.remainingMinutes=4321;
    v.regions={{"US Central",23},{"US East",41}};
    const char* names[]={"Starfield","Halo Infinite","Cyberpunk 2077","The Witcher 3: Wild Hunt - Complete Edition","Forza Horizon 5","Control","Hades II","Sea of Thieves",
        "Warhammer 40,000: Space Marine 2 - Ultra Edition","Baldur's Gate 3","No Man's Sky","Pok\xC3\xA9 \xC3\x89lan","Diablo IV","Satisfactory","Path of Exile 2","Fortnite","Elden Ring","Valheim","Palworld","Stardew Valley","Factorio","Hollow Knight","Destiny 2","Apex Legends"};
    const char* stores[]={"Xbox","Steam","Epic Games Store","GOG","Ubisoft Connect","Battle.net"};
    for(unsigned i=0;i<std::size(names);++i) {
        const auto id=std::to_string(i);
        LibraryItem item{names[i],stores[i%6],"art"+id,i==5?"":"hero"+id,i%3==0,i==0||i==3||i==6,{},"app-"+id};
        if(i==0) { // Starfield: owned on Xbox and Steam
            item.owned=true;item.store="Xbox";
            item.stores={{0,"100","Xbox",true,true,true},{1,"101","Steam",true,true,false}};
        } else if(i==3) { // The Witcher 3: multi-store (Xbox, Steam, GOG owned + Epic)
            item.owned=true;item.store="Xbox";
            item.stores={{10,"110","Xbox",true,true,true},{11,"111","Steam",true,true,false},{12,"112","GOG",true,true,false},{13,"113","Epic Games Store",false,false,false}};
        } else if(i==2) { // Cyberpunk 2077: multi-store not owned
            item.owned=false;item.store="Steam";
            item.stores={{20,"120","Steam",false,false,false},{21,"121","GOG",false,false,false},{22,"122","Epic Games Store",false,false,false}};
        } else if(i==6) { // Hades II: owned on Steam + Epic
            item.owned=true;item.store="Steam";
            item.stores={{30,"130","Steam",true,true,true},{31,"131","Epic Games Store",true,true,false}};
        } else {
            item.stores={{i,std::to_string(200+i),item.store,item.owned,false,item.owned}};
        }
        v.games.push_back(std::move(item));
    }
    return v;
}
// Use a single live renderer across page changes, incomplete artwork and empty snapshots.
// Static screenshots create a new renderer per screen and never exercise these lifetimes.
void browse(Canvas& c) {
    Interface screen(c.d2d.get(),c.write.get());
    const auto cover=c.art(1,false),hero=c.art(2,true);
    for(unsigned i=0;i<192;++i) {
        auto v=library();UiState ui;
        ui.tab=static_cast<ConsoleTab>((i/12)%static_cast<unsigned>(ConsoleTab::count));ui.selected=(i*7)%24;
        ui.searchOnResults=i%3!=0;ui.settingRow=i%static_cast<unsigned>(Setting::count);
        v.page=i/48;
        if(i%12==0){v.catalogLoading=true;v.games.clear();}
        else if(i%12==1)v.games.resize(1);
        else if(i%12==8&&ui.tab==ConsoleTab::allGames)ui.dialog=Dialog::details;
        for(auto& g:v.games){g.hero+=std::to_string(v.page);g.art+=std::to_string(v.page);}
        const auto wanted=screen.artwork(v,ui);
        unsigned added=0;
        for(const auto& url:wanted)if(!screen.hasArt(url)) {
            screen.addArt(url,url.starts_with("hero")?hero:cover,wanted);
            if(++added==2)break;
        }
        c.d2d->BeginDraw();screen.draw(v,ui,10000000+i*8333);check_hresult(c.d2d->EndDraw());
    }
}
void all(Canvas& c) {
    browse(c);
    UiState ui;const auto home=library();
    c.shot("01-my-games",home,ui);ui.selected=17;c.shot("02-my-games-lower-row",home,ui);
    auto favs=home;favs.catalogMode=CatalogMode::favorites;favs.hasNext=false;favs.games={home.games[0],home.games[3],home.games[6]};
    ui={};ui.tab=ConsoleTab::favorites;c.shot("01b-my-favorites",favs,ui);
    auto emptyFavs=favs;emptyFavs.games.clear();c.shot("01c-my-favorites-empty",emptyFavs,ui);
    auto failedFavs=emptyFavs;failedFavs.catalogFailed=true;failedFavs.message="Favorites request failed (HTTP 503)";c.shot("01d-my-favorites-failed",failedFavs,ui);
    ui={};ui.tab=ConsoleTab::allGames;ui.selected=3;auto browse=home;browse.catalogMode=CatalogMode::browse;c.shot("03-all-games",browse,ui);c.shot("04-no-artwork",browse,ui,false);
    // Give the header a long region name and show both page triggers in the footer.
    auto middle=browse;middle.page=11;middle.regions={{"US Mountain Northwest",123}};
    std::snprintf(middle.limits.plan.tier,sizeof(middle.limits.plan.tier),"PERFORMANCE");
    c.shot("04b-middle-page",middle,ui);
    ui.dialog=Dialog::details;ui.dialogFocus=1;c.shot("05-details",browse,ui);ui.selected=5;ui.dialogFocus=0;c.shot("05b-details-cover-only",browse,ui);ui.selected=3;ui.dialog=Dialog::account;c.shot("06-account",browse,ui);
    ui={};auto v=home;v.games.clear();v.hasNext=false;v.catalogLoading=true;c.shot("07-loading-list",v,ui);
    v.catalogLoading=false;c.shot("08-empty-library",v,ui);v.catalogFailed=true;v.message="GeForce NOW did not answer. Check your connection";c.shot("09-list-failed",v,ui);
    ui.tab=ConsoleTab::search;v.catalogFailed=false;c.shot("10-search",v,ui);
    v=home;v.catalogMode=CatalogMode::search;v.searchQuery="WITCHER";ui.searchInput="WITCHER";ui.keyboardOpen=true;c.shot("11-search-results",v,ui);
    ui.keyboardOpen=false;ui.searchOnResults=true;ui.selected=9;c.shot("12-search-browse",v,ui);
    v.games.clear();ui.searchOnResults=false;v.hasNext=false;c.shot("13-search-nothing",v,ui);
    ui={};ui.tab=ConsoleTab::settings;c.shot("14-settings",home,ui);ui.settingRow=static_cast<unsigned>(Setting::engine);c.shot("14b-settings-connection",home,ui);ui.settingRow=static_cast<unsigned>(Setting::sync);c.shot("15-settings-sync",home,ui);
    v=home;v.limits.device.display120=v.limits.device.vrr=false;v.preferences.sync=SyncMode::vsync;v.preferences.fps=60;v.regions.clear();v.measuring=true;ui.settingRow=static_cast<unsigned>(Setting::vibration);c.shot("16-settings-60hz",v,ui);
    auto fourK=home;fourK.limits.device={Console::seriesX,true,true,true,true,3840,2160,120,true,false};
    fourK.preferences=presetFor(Preset::best,fourK.limits,{});
    ui.settingRow=static_cast<unsigned>(Setting::hdr);c.shot("16b-settings-4k",fourK,ui);
    auto kbmWait=home;kbmWait.preferences.remoteInput=true;kbmWait.remoteInput={true,false,"4829","",opennow::lan::defaultPort,0};
    ui.settingRow=static_cast<unsigned>(Setting::remoteInput);c.shot("16c-settings-kbm-pin",kbmWait,ui);
    auto kbmOn=kbmWait;kbmOn.remoteInput.connected=true;kbmOn.remoteInput.peerName="MacBook-Pro";
    c.shot("16d-settings-kbm-connected",kbmOn,ui);
    ui={};v={};v.screen=Screen::signIn;v.message="Sign in to play your games.";c.shot("17-sign-in",v,ui);
    v.code="ABCD1234";v.url="https://nvidia.com/activate";v.qrUrl="https://login.nvidia.com/activate?code=ABCD1234";v.expiresIn=583;v.canSignOut=true;c.shot("18-sign-in-code",v,ui);
    v=home;v.screen=Screen::loading;v.games.clear();v.message="Loading your library...";c.shot("19-loading",v,ui);
    v=home;v.screen=Screen::launching;v.title="The Witcher 3: Wild Hunt - Complete Edition";v.message="Waiting for a gaming rig...";v.queuePosition=12;c.shot("20-queue",v,ui);
    v.title="Starfield";v.queuePosition=-1;v.message="Starting...";c.shot("21-launching",v,ui);
    v.screen=Screen::error;v.message="Your plan's queue plays ads, which this app cannot show. Start the game in the official GeForce NOW app instead";c.shot("22-error",v,ui);
    v.screen=Screen::streaming;v.games.clear();v.inputReady=true;v.shownFps=119;v.rttMs=23;v.receivedMbps=61.4;v.queueUs=900;v.decodeUs=4100;v.renderUs=2300;
    v.limits.device=fourK.limits.device;v.limits.device.outputHdr=true;v.streamHeight=2160;v.streamFps=120;v.streamHdr=true;v.hdrActive=true;
    v.preferences.stats=true;c.shot("23-statistics",v,ui);ui.quickMenu=true;c.shot("24-quick-menu",v,ui);ui.quickRow=2;v.preferences.sync=SyncMode::vrr;c.shot("25-quick-menu-sync",v,ui);
    ui.quickRow=static_cast<unsigned>(QuickRow::remoteInput);v.preferences.remoteInput=true;v.remoteInput={true,false,"4829","",opennow::lan::defaultPort,0};
    c.shot("25b-quick-menu-kbm",v,ui);
    v.remoteInput.connected=true;v.remoteInput.peerName="MacBook-Pro";
    c.shot("25c-quick-menu-kbm-connected",v,ui);
    v.preferences.remoteInput=false;v.remoteInput={};
    ui.dialog=Dialog::endGame;c.shot("26-end-game",v,ui);ui={};ui.exitHold=.6f;v.preferences.stats=false;c.shot("27-hold-to-end",v,ui);
    ui={};v.inputReady=false;c.shot("28-connecting-controller",v,ui);
}
}
int main(int argc,char** argv) {
    if(argc!=2){std::fprintf(stderr,"ui-shots <directory>\n");return 2;}
    winrt::init_apartment();
    try {std::filesystem::create_directories(argv[1]);Canvas canvas(argv[1]);all(canvas);}
    catch(const winrt::hresult_error& e){std::fprintf(stderr,"hr=0x%08x\n",static_cast<unsigned>(e.code().value));return 1;}
    return 0;
}
