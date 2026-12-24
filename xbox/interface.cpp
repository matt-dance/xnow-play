// SPDX-License-Identifier: GPL-3.0-or-later
#include "interface.hpp"
#include "library_grid.hpp"
#include "vendor/qrcodegen.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <utility>
using winrt::check_hresult;using winrt::com_ptr;
using opennow::Screen;using opennow::Snapshot;
namespace {
constexpr float W=Interface::width,H=Interface::height;
// Everything readable stays inside this: a TV may hide the outer 5%.
constexpr float left=96,right=1824,top=54,bottom=1026;
constexpr Box tray{left,118,right-left,828};
constexpr float contentX=128,contentW=1664,gridY=144,resultsY=164,gap=20;
// NVIDIA's covers are 628x888. A tile is one whole cover with its name and store below.
constexpr float tileW=(contentW-(consoleGrid::columns-1)*gap)/consoleGrid::columns,coverH=tileW*888/628,captionH=66,tileH=coverH+captionH,rowPitch=tileH+16;
constexpr float messageX=160;
constexpr std::uint64_t artFadeUs=160000,openUs=180000,backdropUs=300000,skeletonDelayUs=150000;
constexpr Color shell{.043f,.059f,.102f},ink{.957f,.969f,1},muted{.725f,.776f,.863f},accent{.498f,.831f,1},mint{.431f,.906f,.718f},
    warn{1,.82f,.4f},danger{.788f,.227f,.247f},surface{.106f,.137f,.208f},panel{.067f,.09f,.149f},black{0,0,0};
// Ease out, never past the end.
float eased(std::uint64_t now,std::uint64_t since,std::uint64_t length) {
    if(now>=since+length||now<since)return 1;
    const float t=1-static_cast<float>(now-since)/length;return 1-t*t*t;
}
D2D1_COLOR_F d2d(Color c) {return {c.r,c.g,c.b,c.a};}
D2D1_RECT_F rect(Box b) {return {b.x,b.y,b.x+b.w,b.y+b.h};}
D2D1_ROUNDED_RECT rounded(Box b,float radius) {return {rect(b),radius,radius};}
std::wstring wide(std::string_view s) {
    const int bytes=static_cast<int>(s.size());std::wstring out(static_cast<std::size_t>(std::max(0,MultiByteToWideChar(CP_UTF8,0,s.data(),bytes,nullptr,0))),L'\0');
    MultiByteToWideChar(CP_UTF8,0,s.data(),bytes,out.data(),static_cast<int>(out.size()));return out;
}
std::string utf8(const wchar_t* s) {
    const int n=WideCharToMultiByte(CP_UTF8,0,s,-1,nullptr,0,nullptr,nullptr);if(n<=1)return {};
    std::string out(static_cast<std::size_t>(n),'\0');WideCharToMultiByte(CP_UTF8,0,s,-1,out.data(),n,nullptr,nullptr);out.pop_back();return out;
}
std::string clockText() {
    wchar_t time[32]{};return GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT,TIME_NOSECONDS,nullptr,nullptr,time,static_cast<int>(std::size(time)))?utf8(time):"";
}
std::string number(int n) {return std::to_string(n);}
Box place(unsigned index,bool featured,float y) {
    const auto c=consoleGrid::cellOf(index,featured);
    return {contentX+c.col*(tileW+gap),y+c.row*rowPitch,c.colSpan*tileW+(c.colSpan-1)*gap,tileH};
}
// The picture inside a tile. The wide tile shows NVIDIA's 16:9 artwork.
Box artBox(Box tile) {return {tile.x,tile.y,tile.w,tile.w>tileW+1?tile.w*9/16:coverH};}
bool featuredGrid(const Snapshot& v,const UiState& ui) {return v.page==0&&(ui.tab==ConsoleTab::myGames||ui.tab==ConsoleTab::allGames);}
bool searching(const UiState& ui) {return ui.tab==ConsoleTab::search&&!ui.searchOnResults;}
// The data center games will use, when its delay is known.
const opennow::Region* dataCenter(const Snapshot& v) {
    const opennow::Region* best=nullptr;
    for(const auto& r:v.regions) {
        if(!v.preferences.region.empty()){if(r.name==v.preferences.region)return &r;}
        else if(r.latencyMs&&(!best||r.latencyMs<best->latencyMs))best=&r;
    }
    return best;
}
std::string picture(const opennow::Preferences& p) {return number(p.height)+"p at "+number(p.fps)+" FPS";}
// Some messages come as phrases; on these screens they stand on their own.
std::string sentence(std::string text) {if(!text.empty()&&std::isalnum(static_cast<unsigned char>(text.back())))text+='.';return text;}
std::string firstLetter(const std::string& title) {return title.empty()||static_cast<unsigned char>(title[0])>=0x80?"":title.substr(0,1);}
const opennow::LibraryItem* selectedGame(const Snapshot& v,const UiState& ui) {return ui.selected<v.games.size()?&v.games[ui.selected]:nullptr;}
}
Interface::Interface(ID2D1DeviceContext* context,IDWriteFactory* write) {
    d2d_.copy_from(context);write_.copy_from(write);d2d_->GetFactory(factory_.put());
    const D2D1_COLOR_F white{1,1,1,1};check_hresult(d2d_->CreateSolidColorBrush(&white,nullptr,brush_.put()));
    D2D1_STROKE_STYLE_PROPERTIES style{};style.startCap=style.endCap=style.dashCap=D2D1_CAP_STYLE_ROUND;style.lineJoin=D2D1_LINE_JOIN_ROUND;style.miterLimit=10;
    check_hresult(factory_->CreateStrokeStyle(&style,nullptr,0,round_.put()));
    d2d_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    large_=font(54,true,true);headline_=font(40,true);title_=font(30,true);item_=font(26,true);label_=font(26,false);
    small_=font(22,false);strongSmall_=font(22,true);key_=font(20,true);body_=font(24,false,true);note_=font(22,false,true);
    code_=font(92,true);
}
Interface::Font Interface::font(float size,bool strong,bool wrap) {
    Font f;
    check_hresult(write_->CreateTextFormat(L"Segoe UI",nullptr,strong?DWRITE_FONT_WEIGHT_SEMI_BOLD:DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_FONT_STYLE_NORMAL,DWRITE_FONT_STRETCH_NORMAL,size,L"en-US",f.put()));
    if(!wrap) {
        check_hresult(f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP));
        check_hresult(f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER));
    }
    com_ptr<IDWriteInlineObject> ellipsis;check_hresult(write_->CreateEllipsisTrimmingSign(f.get(),ellipsis.put()));
    const DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER,0,0};
    check_hresult(f->SetTrimming(&trim,ellipsis.get()));
    return f;
}
void Interface::fill(Box b,float radius,Color c) {
    const auto color=d2d(c);brush_->SetColor(&color);
    if(radius>0){const auto r=rounded(b,radius);d2d_->FillRoundedRectangle(&r,brush_.get());}
    else {const auto r=rect(b);d2d_->FillRectangle(&r,brush_.get());}
}
void Interface::stroke(Box b,float radius,float thickness,Color c) {
    const auto color=d2d(c);brush_->SetColor(&color);const auto r=rounded(b,radius);d2d_->DrawRoundedRectangle(&r,brush_.get(),thickness,nullptr);
}
void Interface::gradient(Box b,float radius,Color from,Color to,float start) {
    auto& brush=gradients_[{from.r,from.g,from.b,from.a,to.r,to.g,to.b,to.a,start}];
    if(!brush) {
        const D2D1_GRADIENT_STOP stops[]={{start,d2d(from)},{1,d2d(to)}};com_ptr<ID2D1GradientStopCollection> collection;
        check_hresult(static_cast<ID2D1RenderTarget*>(d2d_.get())->CreateGradientStopCollection(stops,2,D2D1_GAMMA_2_2,D2D1_EXTEND_MODE_CLAMP,collection.put()));
        const D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES ends{};
        check_hresult(d2d_->CreateLinearGradientBrush(&ends,nullptr,collection.get(),brush.put()));
    }
    brush->SetStartPoint({b.x,b.y});brush->SetEndPoint({b.x,b.y+b.h});
    if(radius>0){const auto r=rounded(b,radius);d2d_->FillRoundedRectangle(&r,brush.get());}
    else {const auto r=rect(b);d2d_->FillRectangle(&r,brush.get());}
}
// Fills the box, cropping what does not fit.
void Interface::picture(ID2D1Bitmap1* bitmap,Box b,float radius,float opacity) {
    const auto size=bitmap->GetSize();if(size.width<=0||size.height<=0)return;
    if(!pictureBrush_) {
        const D2D1_BITMAP_BRUSH_PROPERTIES1 how{D2D1_EXTEND_MODE_CLAMP,D2D1_EXTEND_MODE_CLAMP,D2D1_INTERPOLATION_MODE_MULTI_SAMPLE_LINEAR};
        check_hresult(d2d_->CreateBitmapBrush(bitmap,&how,nullptr,pictureBrush_.put()));
    }
    const float scale=std::max(b.w/size.width,b.h/size.height);
    const D2D1_MATRIX_3X2_F place{{{scale,0,0,scale,b.x+(b.w-size.width*scale)/2,b.y+(b.h-size.height*scale)/2}}};
    pictureBrush_->SetBitmap(bitmap);pictureBrush_->SetOpacity(opacity);pictureBrush_->SetTransform(&place);
    if(radius>0){const auto r=rounded(b,radius);d2d_->FillRoundedRectangle(&r,pictureBrush_.get());}
    else {const auto r=rect(b);d2d_->FillRectangle(&r,pictureBrush_.get());}
    pictureBrush_->SetBitmap(nullptr); // do not keep evicted artwork alive
}
// Shows the whole picture. One with other proportions than the box stands on a dimmed copy of itself.
void Interface::artwork(ID2D1Bitmap1* bitmap,Box b,float radius,float opacity) {
    const auto size=bitmap->GetSize();if(size.width<=0||size.height<=0)return;
    const float scale=std::min(b.w/size.width,b.h/size.height),w=size.width*scale,h=size.height*scale;
    picture(bitmap,b,radius,opacity);
    if(w>b.w*.97f&&h>b.h*.97f)return;
    fill(b,radius,shell.with(.72f*opacity));picture(bitmap,{b.x+(b.w-w)/2,b.y+(b.h-h)/2,w,h},0,opacity);
}
void Interface::circle(float x,float y,float radius,Color c) {
    const auto color=d2d(c);brush_->SetColor(&color);const D2D1_ELLIPSE e{{x,y},radius,radius};d2d_->FillEllipse(&e,brush_.get());
}
void Interface::line(float x1,float y1,float x2,float y2,float thickness,Color c) {
    const auto color=d2d(c);brush_->SetColor(&color);d2d_->DrawLine({x1,y1},{x2,y2},brush_.get(),thickness,round_.get());
}
void Interface::chevron(float x,float y,int direction,Color c) {
    const float d=direction<0?-5.f:5.f;line(x-d,y-9,x+d,y,3,c);line(x+d,y,x-d,y+9,3,c);
}
void Interface::text(std::string_view value,Box b,const Font& f,Color c,Align align) {
    if(value.empty())return;
    const auto s=wide(value);const auto color=d2d(c);brush_->SetColor(&color);const auto r=rect(b);
    f->SetTextAlignment(align==Align::left?DWRITE_TEXT_ALIGNMENT_LEADING:align==Align::right?DWRITE_TEXT_ALIGNMENT_TRAILING:DWRITE_TEXT_ALIGNMENT_CENTER);
    d2d_->DrawText(s.c_str(),static_cast<UINT32>(s.size()),f.get(),&r,brush_.get(),D2D1_DRAW_TEXT_OPTIONS_CLIP,DWRITE_MEASURING_MODE_NATURAL);
}
float Interface::measure(std::string_view value,const Font& f) {
    const auto s=wide(value);com_ptr<IDWriteTextLayout> layout;DWRITE_TEXT_METRICS m{};
    if(FAILED(write_->CreateTextLayout(s.c_str(),static_cast<UINT32>(s.size()),f.get(),4000,200,layout.put()))||FAILED(layout->GetMetrics(&m)))return 0;
    return std::ceil(m.widthIncludingTrailingWhitespace);
}
float Interface::glyph(Glyph g,float x,float y,bool draw) {
    const bool letter=g<=Glyph::y,wideShape=g>=Glyph::lb&&g<=Glyph::rt;const float w=wideShape?50.f:34.f;
    if(!draw)return w;
    const Color back=ink.with(.14f);
    if(letter) {
        constexpr Color colors[]={{.56f,.85f,.42f},{1,.52f,.5f},{.47f,.72f,1},{1,.84f,.37f}};constexpr const char* names[]={"A","B","X","Y"};
        const auto i=static_cast<unsigned>(g);circle(x+17,y,17,back);text(names[i],{x,y-17,34,33},strongSmall_,colors[i],Align::center);
    } else if(wideShape) {
        constexpr const char* names[]={"LB","RB","LT","RT"};const auto i=static_cast<unsigned>(g)-static_cast<unsigned>(Glyph::lb);
        fill({x,y-16,w,32},i<2?9.f:14.f,back);text(names[i],{x,y-16,w,31},key_,ink,Align::center);
    } else {
        circle(x+17,y,17,back);
        if(g==Glyph::menu)for(float dy:{-6.f,0.f,6.f})line(x+10,y+dy,x+24,y+dy,2.5f,ink);
        else {stroke({x+9,y-7,11,9},1.5f,2,ink);stroke({x+14,y-2,11,9},1.5f,2,ink);}
    }
    return w;
}
float Interface::hints(const std::vector<Hint>& list,float x,float y,Align align) {
    constexpr float inner=10,between=30;float total=0;std::vector<float> widths;
    for(const auto& h:list) {
        widths.push_back(measure(h.label,small_));total+=widths.back()+inner+(total>0?between:0);
        for(const auto g:h.glyphs)total+=glyph(g,0,0,false)+(g==h.glyphs.back()?0:6);
    }
    if(align==Align::right)x-=total;else if(align==Align::center)x-=total/2;
    for(std::size_t i=0;i<list.size();++i) {
        for(const auto g:list[i].glyphs)x+=glyph(g,x,y,true)+(g==list[i].glyphs.back()?0:6);
        x+=inner;text(list[i].label,{x,y-20,widths[i]+4,38},small_,ink);x+=widths[i]+between;
    }
    return total;
}
void Interface::button(Box b,std::string_view label,bool focus,bool dangerous) {
    fill(b,14,focus?(dangerous?danger:accent):ink.with(.1f));
    text(label,{b.x+20,b.y,b.w-40,b.h-2},item_,focus&&!dangerous?shell:ink,Align::center);
}
Box Interface::follow(Box to) {
    if(!placed_){placed_=true;focus_=to;return to;}
    const auto move=[this](float& at,float target){at+=(target-at)*ease_;if(std::abs(target-at)<.4f)at=target;};
    move(focus_.x,to.x);move(focus_.y,to.y);move(focus_.w,to.w);move(focus_.h,to.h);return focus_;
}
void Interface::open(Box area) {
    const float t=eased(now_,openedAt_,openUs);opening_=t<1;
    if(!opening_)return;
    D2D1_LAYER_PARAMETERS1 layer{};layer.contentBounds=rect({area.x-20,area.y-20,area.w+40,area.h+40});layer.maskAntialiasMode=D2D1_ANTIALIAS_MODE_PER_PRIMITIVE;
    layer.maskTransform=D2D1_MATRIX_3X2_F{{{1,0,0,1,0,0}}};layer.opacity=t;d2d_->PushLayer(&layer,nullptr);
}
void Interface::close() {if(opening_){d2d_->PopLayer();opening_=false;}}
void Interface::dim(float alpha) {fill({0,0,W,H},0,black.with(alpha*eased(now_,openedAt_,openUs)));}
void Interface::qr(const std::string& value,float x,float y,float size) {
    std::vector<std::uint8_t> code(qrcodegen_BUFFER_LEN_MAX),scratch(qrcodegen_BUFFER_LEN_MAX);
    if(value.empty()||!qrcodegen_encodeText(value.c_str(),scratch.data(),code.data(),qrcodegen_Ecc_MEDIUM,1,40,qrcodegen_Mask_AUTO,true))return;
    const int n=qrcodegen_getSize(code.data());const float cell=std::floor(size/(n+8)),edge=cell*(n+8);x+=(size-edge)/2;
    fill({x,y,edge,edge},20,{1,1,1});
    for(int j=0;j<n;++j)for(int i=0;i<n;) { // runs, so no seams show between modules
        int end=i;while(end<n&&qrcodegen_getModule(code.data(),end,j))++end;
        if(end>i)fill({x+(i+4)*cell,y+(j+4)*cell,(end-i)*cell,cell+.5f},0,shell);
        i=end+1;
    }
}
void Interface::busy(float x,float y,float w) {
    const float t=static_cast<float>(now_%1600000)/1600000,s=.5f-.5f*std::cos(t*6.2831853f),part=w*.28f;
    fill({x,y,w,6},3,ink.with(.16f));fill({x+(w-part)*s,y,part,6},3,accent);
}
ID2D1Bitmap1* Interface::find(const std::string& url,float* opacity) {
    const auto it=art_.find(url);if(it==art_.end())return nullptr;
    it->second.used=now_;if(opacity)*opacity=eased(now_,it->second.added,artFadeUs);return it->second.bitmap.get();
}
void Interface::addArt(const std::string& url,com_ptr<ID2D1Bitmap1> bitmap,const std::vector<std::string>& keep) {
    constexpr std::size_t most=48;
    while(art_.size()>=most) {
        auto oldest=art_.end();
        for(auto it=art_.begin();it!=art_.end();++it)
            if(std::find(keep.begin(),keep.end(),it->first)==keep.end()&&(oldest==art_.end()||it->second.used<oldest->second.used))oldest=it;
        if(oldest==art_.end())break;
        art_.erase(oldest);
    }
    art_[url]={std::move(bitmap),now_,now_};
}
void Interface::forgetArt() {art_.clear();backdrop_=previousBackdrop_=nullptr;backdropUrl_.clear();}
std::vector<std::string> Interface::artwork(const Snapshot& v,const UiState& ui) const {
    std::vector<std::string> out;const auto count=static_cast<unsigned>(v.games.size());
    if(v.screen==Screen::streaming||!count)return out;
    const auto add=[&](const std::string& url){if(!url.empty()&&std::find(out.begin(),out.end(),url)==out.end())out.push_back(url);};
    const bool featured=featuredGrid(v,ui);const unsigned at=std::min(ui.selected,count-1),first=searching(ui)?0:consoleGrid::firstRow(at,featured);
    const auto row=[&](unsigned r){const auto start=consoleGrid::rowStart(r,featured);
        for(unsigned i=0,n=consoleGrid::rowLength(r,count,featured);i<n;++i){const auto& g=v.games[start+i];add(featured&&start+i==0&&!g.hero.empty()?g.hero:g.art);}};
    if(ui.tab!=ConsoleTab::settings&&!searching(ui)){add(v.games[at].hero);add(v.games[at].art);}
    for(unsigned r=0;r<consoleGrid::visibleRows;++r)row(first+r);
    row(first+consoleGrid::visibleRows);if(first)row(first-1);
    if(ui.tab!=ConsoleTab::settings&&!searching(ui)) {
        if(at+1<count)add(v.games[at+1].hero);
        if(at)add(v.games[at-1].hero);
    }
    return out;
}
Interface::Overlay Interface::overlay(const Snapshot& v,const UiState& ui) noexcept {
    Overlay o;if(v.screen!=Screen::streaming)return o;
    o.stats=v.preferences.stats&&!ui.quickMenu;o.connecting=!v.inputReady;o.quick=ui.quickMenu;
    o.hold=ui.exitHold>.17f?static_cast<int>(ui.exitHold*60):0;
    if(o.quick){o.row=ui.quickRow;o.dialog=ui.dialog;o.focus=ui.dialogFocus;o.sync=v.preferences.sync;o.savedStats=v.preferences.stats;}
    if(o.quick||o.stats){o.fps=v.shownFps;o.rtt=v.rttMs;o.mbps=static_cast<int>(v.receivedMbps*10);}
    return o;
}
bool Interface::overGame(const Snapshot& v,const UiState& ui) noexcept {return !(overlay(v,ui)==Overlay{});}
bool Interface::changed(const Snapshot& v,const UiState& ui,std::uint64_t now) const {
    return !(overlay(v,ui)==drawn_)||(quick_&&now<openedAt_+openUs+50000);
}
void Interface::draw(const Snapshot& v,const UiState& ui,std::uint64_t now) {
    // Moves cover the same distance in the same time at 60 and 120 Hz.
    const float ms=last_&&now>last_?std::min(100.f,(now-last_)/1000.f):100.f;ease_=1-std::exp(-ms/32);now_=last_=now;
    drawn_=overlay(v,ui);
    if((ui.dialog!=dialog_&&ui.dialog!=Dialog::none&&ui.dialog!=Dialog::endGame)||(ui.quickMenu&&!quick_))openedAt_=now;
    dialog_=ui.dialog;quick_=ui.quickMenu;
    if(v.screen==Screen::streaming) {
        placed_=false;
        if(ui.quickMenu)quickMenu(v,ui);
        else if(v.preferences.stats)statistics(v);
        if(drawn_.hold)pill("Keep holding to end the game",ui.exitHold);
        else if(!v.inputReady)pill("Connecting your controller",-1);
        return;
    }
    if(!v.signedIn&&backdrop_)forgetArt();
    backdrop(v,ui);
    if(v.screen==Screen::library)library(v,ui);
    else {
        placed_=false;place_.clear();
        if(v.screen==Screen::signIn)signIn(v);else message(v);
    }
}
void Interface::backdrop(const Snapshot& v,const UiState& ui) {
    if(const auto* game=selectedGame(v,ui);game&&v.screen==Screen::library&&ui.tab!=ConsoleTab::settings&&!searching(ui)) {
        const auto& url=game->hero.empty()?game->art:game->hero;
        // Keeps the last picture until the new one has arrived.
        if(url!=backdropUrl_&&(url.empty()||hasArt(url))) {
            previousBackdrop_=backdrop_;backdrop_=nullptr;if(auto* bitmap=find(url))backdrop_.copy_from(bitmap);
            backdropUrl_=url;backdropAt_=now_;
        }
    }
    const float t=eased(now_,backdropAt_,backdropUs);if(t>=1)previousBackdrop_=nullptr;
    fill({0,0,W,H},0,shell);
    if(previousBackdrop_)picture(previousBackdrop_.get(),{0,0,W,H},0,1);
    if(backdrop_)picture(backdrop_.get(),{0,0,W,H},0,t);else if(previousBackdrop_)fill({0,0,W,H},0,shell.with(t));
    if(v.screen==Screen::library)gradient({0,0,W,H},0,shell.with(.72f),shell.with(.88f));
    else gradient({0,0,W,H},0,shell.with(.74f),shell.with(.9f));
}
void Interface::library(const Snapshot& v,const UiState& ui) {
    // Another list or page: the selection appears there instead of flying across the screen.
    const auto place=number(static_cast<int>(ui.tab))+(searching(ui)?"k":"")+number(static_cast<int>(v.page))+(v.catalogLoading?"l":"")+v.searchQuery;
    if(place!=place_){place_=place;placed_=false;scroll_=-1;}
    if(!v.catalogLoading)loadingSince_=0;else if(!loadingSince_)loadingSince_=now_;
    topBar(v);
    fill(tray,28,panel.with(.8f));stroke({tray.x+.5f,tray.y+.5f,tray.w-1,tray.h-1},28,1,ink.with(.1f));
    if(ui.tab==ConsoleTab::settings)settings(v,ui.settingRow);
    else if(ui.tab==ConsoleTab::search)search(v,ui);
    else catalog(v,ui);
    dock(v,ui);
    if(ui.dialog==Dialog::details)details(v,ui.selected);
    else if(ui.dialog==Dialog::account)account(v,ui.dialogFocus);
}
void Interface::topBar(const Snapshot& v) {
    constexpr float y=80;float x=left;
    x+=glyph(Glyph::view,x,y,true)+12;text("Account",{x,y-20,200,38},strongSmall_,ink);x+=measure("Account",strongSmall_)+16;
    if(const auto plan=opennow::planName(v.limits.plan);!plan.empty())text(plan,{x,y-20,400,38},small_,muted);
    float end=right;
    const auto put=[&](const std::string& s,const Font& f,Color c){if(s.empty())return;const float w=measure(s,f)+2;text(s,{end-w,y-20,w+2,38},f,c);end-=w+36;};
    put(clockText(),strongSmall_,ink);put(::picture(v.preferences),small_,muted);
    if(const auto* r=dataCenter(v))put(r->name+(r->latencyMs?", "+number(static_cast<int>(r->latencyMs))+" ms":""),small_,muted);
}
void Interface::dock(const Snapshot& v,const UiState& ui) {
    constexpr const char* names[]={"My games","All games","Search","Settings"};constexpr float tab=160,pad=6,h=60,y=966,w=4*tab+2*pad,x=(W-w)/2;
    glyph(Glyph::lb,x-64,y+h/2,true);glyph(Glyph::rb,x+w+14,y+h/2,true);
    fill({x,y,w,h},h/2,panel.with(.92f));
    for(unsigned i=0;i<4;++i) {
        const bool on=static_cast<unsigned>(ui.tab)==i;const Box b{x+pad+i*tab,y+pad,tab,h-2*pad};
        if(on)fill(b,b.h/2,ink);
        text(names[i],{b.x,b.y,b.w,b.h-2},on?strongSmall_:small_,on?shell:ink,Align::center);
    }
    std::vector<Hint> does,moves;const bool games=!v.games.empty()&&!v.catalogLoading;
    const auto pages=[&]{if(!games)return;std::vector<Glyph> g;if(v.page)g.push_back(Glyph::lt);if(v.hasNext)g.push_back(Glyph::rt);if(!g.empty())moves.push_back({g,v.page?"Page "+number(static_cast<int>(v.page+1)):"Next page"});};
    if(ui.tab==ConsoleTab::settings) {
        does={{{Glyph::a},"Change"},{{Glyph::x},"Measure delay"}};moves={{{Glyph::b},"Back"}};
    } else if(searching(ui)) {
        does={{{Glyph::a},"Select"},{{Glyph::x},"Delete"},{{Glyph::y},"Search"}};moves={{{Glyph::b},"Back"}};
    } else if(games) {
        does={{{Glyph::a},"Play"},{{Glyph::x},"Details"}};pages();
        if(ui.tab==ConsoleTab::search)moves.push_back({{Glyph::b},"Keyboard"});else does.push_back({{Glyph::y},"Search"});
    } else if(!v.catalogLoading) {
        does={{{Glyph::y},"Search"}}; // the notice itself says what A does
    }
    hints(does,left,y+h/2);hints(moves,right,y+h/2,Align::right);
}
void Interface::tile(const opennow::LibraryItem& game,Box b,bool showOwned) {
    const auto art=artBox(b);const bool wideTile=art.w>tileW+1;const auto& url=wideTile&&!game.hero.empty()?game.hero:game.art;
    float opacity=1;auto* bitmap=find(url,&opacity);if(!bitmap&&wideTile)bitmap=find(game.art,&opacity);
    if(!bitmap||opacity<1) {
        fill(art,12,surface);text(firstLetter(game.title),{art.x,art.y+(art.h-130)/2,art.w,130},code_,ink.with(.22f),Align::center);
    }
    if(bitmap)artwork(bitmap,art,12,opacity);
    const bool owned=showOwned&&game.owned;const float y=art.y+art.h+(wideTile?12.f:8.f),h=wideTile?42.f:30.f;
    text(game.title,{b.x+2,y,b.w-4,h},wideTile?title_:strongSmall_,ink);
    text(owned?"Owned on "+game.store:game.store,{b.x+2,y+h,b.w-4,28},small_,owned?mint:muted);
}
void Interface::skeleton(float y,unsigned rows,bool featured) {
    if(now_<loadingSince_+skeletonDelayUs)return; // most lists arrive before this would be worth showing
    const unsigned count=rows*consoleGrid::columns-(featured?1:0);
    for(unsigned i=0;i<count;++i) {
        const auto c=consoleGrid::cellOf(i,featured);const auto art=artBox(place(i,featured,y));
        const float glow=.5f+.5f*std::sin(static_cast<float>(now_%1800000)/1800000*6.2831853f-c.col*.6f-c.row*.4f);
        const auto color=ink.with(.05f+.05f*glow);
        fill(art,12,color);fill({art.x+2,art.y+art.h+14,art.w*.7f,16},6,color);fill({art.x+2,art.y+art.h+42,art.w*.4f,14},6,color);
    }
}
void Interface::gameGrid(const Snapshot& v,const UiState& ui,bool featured,float y,bool focus) {
    const auto count=static_cast<unsigned>(v.games.size());if(!count)return;
    const unsigned at=std::min(ui.selected,count-1);const float target=focus?consoleGrid::firstRow(at,featured)*rowPitch:0;
    if(scroll_<0)scroll_=target;else {scroll_+=(target-scroll_)*ease_;if(std::abs(target-scroll_)<.4f)scroll_=target;}
    const float shown=(focus?consoleGrid::visibleRows:1)*rowPitch;
    const Box view{tray.x+2,y-12,tray.w-4,shown+4};const auto clip=rect(view);
    d2d_->PushAxisAlignedClip(&clip,D2D1_ANTIALIAS_MODE_ALIASED);
    const unsigned rows=consoleGrid::totalRows(count,featured),first=static_cast<unsigned>(scroll_/rowPitch);
    for(unsigned r=first;r<std::min(rows,first+3);++r) {
        if(y+r*rowPitch-scroll_>view.y+view.h)break;
        const unsigned start=consoleGrid::rowStart(r,featured);
        for(unsigned i=start,n=consoleGrid::rowLength(r,count,featured);i<start+n;++i){auto b=place(i,featured,y);b.y-=scroll_;tile(v.games[i],b,ui.tab!=ConsoleTab::myGames);}
    }
    if(focus){auto b=follow(artBox(place(at,featured,y)));stroke({b.x-5,b.y-scroll_-5,b.w+10,b.h+10},17,4,accent);}
    d2d_->PopAxisAlignedClip();
    if(focus&&rows>consoleGrid::visibleRows) { // how far down the list this is
        const float track=shown-16,part=track*consoleGrid::visibleRows/rows,x=tray.x+tray.w-18;
        fill({x,y,4,track},2,ink.with(.08f));fill({x,y+scroll_/(rows*rowPitch)*track,4,part},2,ink.with(.42f));
    }
}
void Interface::notice(std::string_view heading,std::string_view body,const std::vector<Hint>& actions,float y) {
    constexpr float w=900,x=(W-w)/2;
    text(heading,{x,y,w,56},headline_,ink,Align::center);text(body,{x,y+66,w,100},body_,muted,Align::center);hints(actions,W/2,y+190,Align::center);
}
void Interface::catalog(const Snapshot& v,const UiState& ui) {
    const bool mine=ui.tab==ConsoleTab::myGames;
    if(v.catalogLoading)skeleton(gridY,2,true);
    else if(v.catalogFailed)notice("Could not load games",sentence(v.message),{{{Glyph::a},"Try again"}},420);
    else if(!v.games.empty())gameGrid(v,ui,featuredGrid(v,ui),gridY,true);
    else if(mine)notice("No games in your library yet","Games you own appear here once their store is linked to your GeForce NOW account. You can also look through everything GeForce NOW offers.",{{{Glyph::a},"All games"}},400);
    else notice("No games here","GeForce NOW did not list any games.",{},420);
}
void Interface::search(const Snapshot& v,const UiState& ui) {
    const auto quoted="\""+v.searchQuery+"\"";
    if(ui.searchOnResults) {
        text("Results for "+quoted,{contentX,122,1300,34},item_,ink);
        if(v.catalogLoading)skeleton(resultsY,2,false);else gameGrid(v,ui,false,resultsY,true);
        return;
    }
    const Box field{contentX,142,contentW,64};fill(field,14,shell.with(.7f));stroke(field,14,2,ink.with(.35f));
    const auto& typed=ui.searchInput;const float textX=field.x+24;
    if(typed.empty())text("Type the name of a game",{textX+14,field.y,900,62},label_,muted);
    else text(typed,{textX,field.y,field.w-60,62},label_,ink);
    if(now_/530000%2==0)fill({textX+(typed.empty()?0:std::min(field.w-60,measure(typed,label_)+4)),field.y+16,3,32},0,accent);
    constexpr float space=12,keyW=(contentW-9*space)/10,keyH=60,keysY=226;
    for(unsigned r=0;r<consoleKeyboard::rows;++r)for(unsigned c=0;c<consoleKeyboard::cols;++c) {
        const bool on=ui.keyRow==r&&ui.keyCol==c;const Box b{contentX+c*(keyW+space),keysY+r*(keyH+space),keyW,keyH};
        fill(b,12,on?accent:ink.with(.09f));text(consoleKeyboard::label(r,c),{b.x,b.y,b.w,b.h-2},on?item_:label_,on?shell:ink,Align::center);
    }
    constexpr float labelY=506,rowY=552;
    if(v.catalogLoading){text("Searching for "+quoted,{contentX,labelY,1200,40},item_,ink);skeleton(rowY,1,false);}
    else if(v.catalogFailed)notice("Could not search",sentence(v.message),{{{Glyph::y},"Try again"}},620);
    else if(!v.games.empty()) {
        text("Results for "+quoted,{contentX,labelY,1100,40},item_,ink);
        text("Move down to choose a game",{contentX+contentW-500,labelY,500,40},small_,muted,Align::right);
        gameGrid(v,ui,false,rowY,false);
    } else if(!v.searchQuery.empty())notice("Nothing found for "+quoted,"Check the spelling, or try a shorter part of the name.",{},640);
    else notice("Find any game on GeForce NOW","Matching games appear here. Those you already own are marked.",{},640);
}
void Interface::settings(const Snapshot& v,unsigned selected) {
    constexpr float rowH=60,listW=1072;
    const auto rows=opennow::settingRows(v.preferences,v.limits,v.regions);
    const auto heading=[](unsigned row)->const char*{return row==static_cast<unsigned>(opennow::Setting::preset)?"Picture":row==static_cast<unsigned>(opennow::Setting::sync)?"While playing":row==static_cast<unsigned>(opennow::Setting::deadzone)?"Controller":nullptr;};
    std::vector<float> at;float y=132;
    for(unsigned i=0;i<rows.size();++i){if(heading(i))y+=i?52.f:50.f;at.push_back(y);y+=rowH;}
    const auto focus=follow({contentX,at[std::min<std::size_t>(selected,at.size()-1)],listW,rowH-4});
    fill(focus,12,accent.with(.16f));stroke({focus.x+1,focus.y+1,focus.w-2,focus.h-2},12,3,accent);
    for(unsigned i=0;i<rows.size();++i) {
        if(const char* name=heading(i))text(name,{contentX+20,at[i]-44,600,38},strongSmall_,muted);
        const bool on=i==selected;const float middle=at[i]+rowH/2-2,end=contentX+listW-(on?56.f:20.f);
        text(rows[i].name,{contentX+20,at[i],380,rowH-6},on?item_:label_,ink);
        text(rows[i].value,{contentX+410,at[i],end-contentX-410,rowH-6},on?item_:label_,on?ink:muted,Align::right);
        if(on){const float w=std::min(end-contentX-410,measure(rows[i].value,item_));chevron(end-w-28,middle,-1,accent);chevron(end+28,middle,1,accent);}
    }
    constexpr float x=1256,w=contentX+contentW-x;const auto setting=static_cast<opennow::Setting>(selected);
    text(rows[std::min<std::size_t>(selected,rows.size()-1)].name,{x,182,w,48},title_,ink);
    text(opennow::settingHelp(setting,v.preferences,v.limits),{x,240,w,200},body_,ink);
    text(opennow::appliesInGame(setting)?"Changes right away, even during a game.":"Applies to the next game you start.",{x,446,w,64},note_,muted);
    line(x,540,x+w,540,1.5f,ink.with(.18f));
    float factY=562;const auto fact=[&](const char* name,const std::string& value) {
        if(value.empty())return;text(name,{x,factY,180,40},small_,muted);text(value,{x+184,factY,w-184,40},small_,ink);factY+=48;
    };
    const auto& plan=v.limits.plan;const auto& device=v.limits.device;
    fact("Console",opennow::consoleName(device.console));
    fact("TV",device.display120?"Supports 120 Hz":"60 Hz only");
    fact("Membership",opennow::planName(plan));
    if(plan.loaded)fact("Play time",plan.unlimited?"Unlimited":plan.remainingMinutes>=0?number(plan.remainingMinutes/60)+" h "+number(plan.remainingMinutes%60)+" min left":"");
    const auto* region=dataCenter(v);
    fact("Data center",v.measuring?"Measuring delay...":region?region->name+(region->latencyMs?", "+number(static_cast<int>(region->latencyMs))+" ms":""):v.preferences.region.empty()?"Chosen by NVIDIA":v.preferences.region);
}
void Interface::details(const Snapshot& v,unsigned selected) {
    if(selected>=v.games.size())return;
    const auto& game=v.games[selected];
    constexpr float edge=16,w=1120,artW=w-2*edge,artH=artW*9/16,h=edge+artH+192,x=(W-w)/2,y=(H-h)/2,inner=w-96,below=y+edge+artH;
    dim(.68f);open({x,y,w,h});
    fill({x,y,w,h},28,panel);
    const Box art{x+edge,y+edge,artW,artH};float opacity=1;auto* bitmap=find(game.hero.empty()?game.art:game.hero,&opacity);
    if(!bitmap)bitmap=find(game.art,&opacity);
    if(!bitmap||opacity<1)fill(art,16,surface);
    if(bitmap)artwork(bitmap,art,16,opacity);
    text(game.title,{x+48,below+18,inner,60},headline_,ink);
    text(game.owned?"Owned on "+game.store:game.store,{x+48,below+80,inner,40},label_,game.owned?mint:ink);
    text("Plays in "+::picture(v.preferences)+", up to "+number(v.preferences.mbps)+" Mb/s",{x+48,below+122,inner,40},small_,muted);
    hints({{{Glyph::a},"Play"},{{Glyph::b},"Close"}},x+w-48,below+142,Align::right);
    close();
}
void Interface::account(const Snapshot& v,unsigned focus) {
    constexpr float w=760,h=400,x=(W-w)/2,y=(H-h)/2,inner=w-96;
    dim(.68f);open({x,y,w,h});fill({x,y,w,h},28,panel);
    text("Your account",{x+48,y+40,inner,54},headline_,ink);
    const auto plan=opennow::planName(v.limits.plan);
    text((plan.empty()?"Signed in to GeForce NOW.":"Signed in to GeForce NOW with the "+plan+" membership.")+" Signing out removes the account from this Xbox until you sign in again.",{x+48,y+112,inner,120},body_,muted);
    constexpr float each=(inner-20)/2;
    button({x+48,y+h-112,each,64},"Stay signed in",focus==0);button({x+48+each+20,y+h-112,each,64},"Sign out",focus==1,true);
    close();
}
void Interface::message(const Snapshot& v) {
    constexpr float w=1200;std::string heading;std::vector<Hint> actions;bool waiting=true;
    switch(v.screen) {
    case Screen::launching:heading=v.title.empty()?"Starting your game":v.title;actions={{{Glyph::b},"Cancel"}};break;
    case Screen::ending:heading=v.title.empty()?"One moment":v.title;break;
    case Screen::error:heading=v.title.empty()?"Something went wrong":"Something went wrong with "+v.title;
        actions={{{Glyph::a},v.signedIn?"Back to games":"Continue"}};waiting=false;break;
    case Screen::loading:heading="Getting your games";break;
    default:heading="GeForce NOW";break;
    }
    if(v.screen!=Screen::error&&v.screen!=Screen::launching&&v.screen!=Screen::ending&&v.canSignOut)actions={{{Glyph::b},"Sign out"}};
    text(heading,{messageX,360,w,150},large_,ink);float y=360+(measure(heading,large_)>w?150.f:84.f);
    if(v.screen==Screen::launching&&v.queuePosition>0) {
        text("Number "+number(v.queuePosition)+" in the queue",{messageX,y,w,50},title_,warn);y+=54;
    }
    text(v.screen==Screen::error?sentence(v.message):v.message,{messageX,y,900,110},body_,v.screen==Screen::error?ink:muted);y+=waiting?64.f:120.f;
    if(waiting){busy(messageX,y,520);y+=56;}
    if(!actions.empty()){hints(actions,messageX,y+24);y+=80;}
    if(v.screen==Screen::launching)hints({{{Glyph::view,Glyph::menu},"Press both while playing for the Quick Menu. Hold them to end the game."}},messageX,bottom-24);
}
void Interface::signIn(const Snapshot& v) {
    if(v.code.empty()) {
        text("Sign in to GeForce NOW",{messageX,360,1200,80},large_,ink);
        text(sentence(v.message),{messageX,450,900,110},body_,muted);hints({{{Glyph::a},"Get a sign-in code"}},messageX,590);return;
    }
    constexpr float w=940;
    text("Sign in to GeForce NOW",{messageX,210,w,80},large_,ink);
    text("Scan the QR code with your phone, or open this address on any device:",{messageX,312,w,40},body_,muted);
    text(v.url,{messageX,352,w,48},title_,accent);
    text("Then check that it shows this code:",{messageX,448,w,40},body_,muted);
    text(v.code,{messageX-4,488,w,124},code_,ink);
    char expiry[48];std::snprintf(expiry,sizeof(expiry),"Expires in %u:%02u",v.expiresIn/60,v.expiresIn%60);
    text(expiry,{messageX,640,w,40},small_,v.expiresIn<60?warn:muted);
    text("This Xbox continues by itself once you approve.",{messageX,680,w,40},small_,muted);
    if(v.canSignOut)hints({{{Glyph::b},"Cancel"}},messageX,790);
    qr(v.qrUrl.empty()?v.url:v.qrUrl,1220,250,540);
}
void Interface::statistics(const Snapshot& v) {
    char line[96];char fps[16]="--",ms[16]="--",mbps[16]="--";
    if(v.shownFps>=0)std::snprintf(fps,sizeof(fps),"%d",v.shownFps);
    if(v.rttMs>=0)std::snprintf(ms,sizeof(ms),"%d",v.rttMs);
    if(v.receivedMbps>=0)std::snprintf(mbps,sizeof(mbps),"%.0f",v.receivedMbps);
    std::snprintf(line,sizeof(line),"%s FPS    %s ms    %s Mb/s",fps,ms,mbps);
    const float w=measure(line,strongSmall_)+36;fill({left,top,w,42},12,shell.with(.78f));text(line,{left+18,top,w,40},strongSmall_,ink);
}
void Interface::quickMenu(const Snapshot& v,const UiState& ui) {
    constexpr float w=640,h=bottom-top,x=left,y=top,inner=w-80;
    open({x,y,w,h});fill({x,y,w,h},28,panel.with(.95f));stroke({x+.5f,y+.5f,w-1,h-1},28,1,ink.with(.12f));
    text(v.title.empty()?"Quick Menu":v.title,{x+40,y+32,inner,52},title_,ink);
    char value[32];const auto metric=[&](unsigned i,const char* name) {
        const float mx=x+40+(i%2)*(inner/2),my=y+112+(i/2)*96.f;
        text(name,{mx,my,inner/2-12,34},small_,muted);text(value,{mx,my+34,inner/2-12,44},title_,ink);
    };
    const auto number=[&](const char* format,double n,bool known){if(known)std::snprintf(value,sizeof(value),format,n);else std::snprintf(value,sizeof(value),"Measuring");};
    number("%.0f ms",v.rttMs,v.rttMs>=0);metric(0,"Network delay");
    const unsigned here=v.queueUs+v.decodeUs+v.renderUs;number("%.1f ms",here/1000.0,here>0);metric(1,"Console delay");
    number("%.0f FPS",v.shownFps,v.shownFps>=0);metric(2,"Frame rate");
    number("%.0f Mb/s",v.receivedMbps,v.receivedMbps>=0);metric(3,"Bitrate");
    line(x+40,y+318,x+w-40,y+318,1.5f,ink.with(.18f));
    if(ui.dialog==Dialog::endGame) {
        text("End this game?",{x+40,y+346,inner,52},title_,ink);
        text("Anything the game has not saved yet is lost.",{x+40,y+402,inner,70},body_,muted);
        button({x+40,y+490,inner,68},"Keep playing",ui.dialogFocus==0);button({x+40,y+572,inner,68},"End game",ui.dialogFocus==1,true);
        hints({{{Glyph::a},"Select"},{{Glyph::b},"Back"}},x+40,y+h-50);
    } else {
        constexpr const char* names[]={"Resume","Stream statistics","Display sync","End game"};
        const std::string values[]={"",v.preferences.stats?"Shown":"Hidden",opennow::syncModeName(v.preferences.sync),""};
        for(unsigned i=0;i<4;++i) {
            const Box b{x+24,y+342+i*76.f,w-48,68};const bool on=ui.quickRow==i;
            if(on)fill(b,14,accent);
            text(names[i],{b.x+18,b.y,300,b.h-2},on?item_:label_,on?shell:ink);text(values[i],{b.x+260,b.y,b.w-278,b.h-2},on?item_:label_,on?shell:muted,Align::right);
        }
        if(static_cast<QuickRow>(ui.quickRow)==QuickRow::sync)text(opennow::settingHelp(opennow::Setting::sync,v.preferences,v.limits),{x+42,y+664,inner,150},note_,muted);
        hints({{{Glyph::a},"Select"},{{Glyph::b},"Back to the game"}},x+40,y+h-50);
    }
    close();
}
void Interface::pill(std::string_view label,float progress) {
    const float w=measure(label,strongSmall_)+64,h=progress<0?54.f:66.f,x=(W-w)/2;
    fill({x,top,w,h},16,shell.with(.88f));text(label,{x,top,w,52},strongSmall_,ink,Align::center);
    if(progress>=0){fill({x+32,top+50,w-64,6},3,ink.with(.2f));fill({x+32,top+50,std::max(6.f,(w-64)*std::min(1.f,progress)),6},3,warn);}
}
