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
constexpr Box tray{left,120,right-left,826};
constexpr float contentX=128,contentW=1664,gridY=144,resultsY=212,gap=20;
constexpr float tileRadius=8,panelRadius=14;
// NVIDIA's covers are 628x888. A tile is one whole cover with its name and store below.
struct GridMetrics { float tileW,coverH,captionH,tileH,gapX,rowPitch; };
constexpr GridMetrics catalogMetrics() noexcept {
    constexpr float tw=(contentW-(consoleGrid::columns-1)*gap)/consoleGrid::columns,ch=tw*888.f/628.f,cap=66.f,th=ch+cap;
    return {tw,ch,cap,th,gap,th+16.f};
}
constexpr GridMetrics searchMetrics() noexcept {
    // Fits two full rows cleanly between the top search bar (y=132..190) and the footer divider (y=954).
    constexpr float ch=282.f,tw=ch*628.f/888.f,cap=64.f,th=ch+cap;
    constexpr float gx=(contentW-consoleGrid::columns*tw)/(consoleGrid::columns-1);
    return {tw,ch,cap,th,gx,th+12.f};
}
constexpr GridMetrics gridMetrics(bool compact) noexcept { return compact?searchMetrics():catalogMetrics(); }
constexpr float tileW=catalogMetrics().tileW,coverH=catalogMetrics().coverH,captionH=catalogMetrics().captionH,tileH=catalogMetrics().tileH,rowPitch=catalogMetrics().rowPitch;
constexpr float messageX=160;
constexpr std::uint64_t artFadeUs=160000,openUs=190000,tabUs=135000,screenUs=170000,backdropUs=300000,skeletonDelayUs=150000;
constexpr Color shell{.047f,.055f,.078f},ink{.98f,.985f,.99f},muted{.74f,.76f,.80f},accent{.46f,.9f,.31f},ownedText{.62f,.93f,.64f},
    warn{1,.80f,.34f},danger{.82f,.22f,.24f},surface{.15f,.165f,.20f},panel{.098f,.108f,.135f},card{.11f,.122f,.155f},black{0,0,0};
// Cubic ease-out, never past the end.
float eased(std::uint64_t now,std::uint64_t since,std::uint64_t length) {
    if(now>=since+length||now<since)return 1;
    const float t=1-static_cast<float>(now-since)/length;return 1-t*t*t;
}
D2D1_COLOR_F d2d(Color c) {return {c.r,c.g,c.b,c.a};}
D2D1_RECT_F rect(Box b) {return {b.x,b.y,b.x+b.w,b.y+b.h};}
D2D1_ROUNDED_RECT rounded(Box b,float radius) {return {rect(b),radius,radius};}
// Applies local transform before base transform in Direct2D's row-vector convention.
D2D1_MATRIX_3X2_F combine(const D2D1_MATRIX_3X2_F& local,const D2D1_MATRIX_3X2_F& base) noexcept {
    return {{{
        local.m11*base.m11+local.m12*base.m21,
        local.m11*base.m12+local.m12*base.m22,
        local.m21*base.m11+local.m22*base.m21,
        local.m21*base.m12+local.m22*base.m22,
        local.dx*base.m11+local.dy*base.m21+base.dx,
        local.dx*base.m12+local.dy*base.m22+base.dy
    }}};
}
Color latencyColor(int ms) noexcept {
    if(ms<=0)return muted;
    if(ms<35)return accent;
    if(ms<75)return warn;
    return danger;
}
std::wstring wide(std::string_view s) {
    const int bytes=static_cast<int>(s.size());std::wstring out(static_cast<std::size_t>(std::max(0,MultiByteToWideChar(CP_UTF8,0,s.data(),bytes,nullptr,0))),L'\0');
    MultiByteToWideChar(CP_UTF8,0,s.data(),bytes,out.data(),static_cast<int>(out.size()));return out;
}
std::string utf8(const wchar_t* s) {
    const int n=WideCharToMultiByte(CP_UTF8,0,s,-1,nullptr,0,nullptr,nullptr);if(n<=1)return {};
    std::string out(static_cast<std::size_t>(n),'\0');WideCharToMultiByte(CP_UTF8,0,s,-1,out.data(),n,nullptr,nullptr);out.pop_back();return out;
}
std::string queryClockText() {
    wchar_t time[32]{};return GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT,TIME_NOSECONDS,nullptr,nullptr,time,static_cast<int>(std::size(time)))?utf8(time):"";
}
std::string number(int n) {return std::to_string(n);}
Box place(unsigned index,bool featured,float y,bool compact=false) {
    const auto m=gridMetrics(compact);const auto c=consoleGrid::cellOf(index,featured);
    return {contentX+c.col*(m.tileW+m.gapX),y+c.row*m.rowPitch,c.colSpan*m.tileW+(c.colSpan-1)*m.gapX,m.tileH};
}
// The picture inside a tile. The wide tile shows NVIDIA's 16:9 artwork.
Box artBox(Box tile,bool compact=false) {
    const auto m=gridMetrics(compact);
    return {tile.x,tile.y,tile.w,tile.w>m.tileW+1?tile.w*9/16:m.coverH};
}
Box inflate(Box b,float dx,float dy) noexcept {return {b.x-dx,b.y-dy,b.w+2*dx,b.h+2*dy};}
bool featuredGrid(const Snapshot& v,const UiState& ui) {return v.page==0&&(ui.tab==ConsoleTab::myLibrary||ui.tab==ConsoleTab::allGames);}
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
std::string picture(const opennow::Preferences& p,const opennow::Device& d) {
    return (p.height==2160?"4K":number(p.height)+"p")+" at "+number(p.fps)+" FPS"+(opennow::usesHdr(p,d)?" HDR":"");
}
std::string output(const opennow::Device& d) {
    if(!d.outputHeight||!d.outputHz)return "Not reported";
    return number(d.outputWidth)+" x "+number(d.outputHeight)+" at "+number(d.outputHz)+" Hz"+(d.outputHdr?" HDR":"");
}
// Some messages come as phrases; on these screens they stand on their own.
std::string sentence(std::string text) {if(!text.empty()&&std::isalnum(static_cast<unsigned char>(text.back())))text+='.';return text;}
std::string firstLetter(const std::string& title) {return title.empty()||static_cast<unsigned char>(title[0])>=0x80?"":title.substr(0,1);}
const opennow::LibraryItem* selectedGame(const Snapshot& v,const UiState& ui) {return ui.selected<v.games.size()?&v.games[ui.selected]:nullptr;}
std::string tileStoreLabel(const opennow::LibraryItem& game,bool showOwned,bool& showDot) {
    const auto n=game.stores.size();
    showDot=showOwned&&game.owned;
    if(n<=1)return showDot?"Owned on "+game.store:game.store;
    if(n==2&&game.stores[0].store.size()+game.stores[1].store.size()<=16)
        return (showDot?"Owned · ":"")+game.stores[0].store+" · "+game.stores[1].store;
    return (showDot?"Owned · ":"")+game.store+" +"+std::to_string(n-1);
}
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
void Interface::shadow(Box b,float radius,float spread,float alpha) {
    fill({b.x-spread*.4f,b.y+spread*.55f,b.w+spread*.8f,b.h+spread*.4f},radius+spread*.35f,black.with(alpha*.45f));
    fill({b.x-spread*.15f,b.y+spread*.25f,b.w+spread*.3f,b.h+spread*.15f},radius+spread*.15f,black.with(alpha*.55f));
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
void Interface::star(float x,float y,float radius,Color c,bool filled) {
    com_ptr<ID2D1PathGeometry> geo;com_ptr<ID2D1GeometrySink> sink;
    if(FAILED(factory_->CreatePathGeometry(geo.put()))||FAILED(geo->Open(sink.put())))return;
    D2D1_POINT_2F pts[10]{};
    for(int i=0;i<10;++i) {
        const float a=-1.5707963f+i*.62831853f,r=(i%2==0)?radius:radius*.44f;
        pts[i]={x+r*std::cos(a),y+r*std::sin(a)};
    }
    sink->BeginFigure(pts[0],filled?D2D1_FIGURE_BEGIN_FILLED:D2D1_FIGURE_BEGIN_HOLLOW);
    sink->AddLines(pts+1,9);
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    if(FAILED(sink->Close()))return;
    const auto color=d2d(c);brush_->SetColor(&color);
    if(filled)d2d_->FillGeometry(geo.get(),brush_.get());
    else d2d_->DrawGeometry(geo.get(),brush_.get(),2.f,round_.get());
}
// Draw the tab symbols at the same weight without relying on an icon font on the console.
void Interface::tabIcon(ConsoleTab tab,float x,float y,Color c) {
    constexpr float weight=2.5f;
    switch(tab) {
    case ConsoleTab::favorites:
        star(x,y,10,c,true);
        break;
    case ConsoleTab::myLibrary:
        for(float dx:{-10.f,-3.f})stroke({x+dx,y-10,4,20},1,2,c);
        line(x+5,y-9,x+10,y+9,4,c);
        break;
    case ConsoleTab::allGames:
        for(float dx:{-10.f,2.f})for(float dy:{-10.f,2.f})stroke({x+dx,y+dy,8,8},1,2,c);
        break;
    case ConsoleTab::search:
        stroke({x-10,y-10,16,16},8,weight,c);line(x+4,y+4,x+11,y+11,weight,c);
        break;
    case ConsoleTab::settings:
        stroke({x-8,y-8,16,16},8,weight,c);circle(x,y,3,c);
        for(int i=0;i<8;++i) {
            const float a=i*.78539816f,dx=std::cos(a),dy=std::sin(a);
            line(x+8*dx,y+8*dy,x+10*dx,y+10*dy,3.5f,c);
        }
        break;
    case ConsoleTab::count:break;
    }
}
void Interface::focusRing(Box b,float radius) {
    // Soft outer glow + dark contrast separator + crisp breathing accent ring.
    const float pulse=.92f+.08f*std::sin(static_cast<float>(now_%2400000)/2400000*6.2831853f);
    const Box ring{b.x-5,b.y-5,b.w+10,b.h+10};
    stroke(inflate(ring,4,4),radius+9,7,accent.with(.12f*pulse));
    stroke(inflate(ring,1.5f,1.5f),radius+6.5f,5,accent.with(.24f*pulse));
    stroke(ring,radius+5,9,black.with(.82f));
    stroke(ring,radius+5,4.2f,accent.with(pulse));
}
void Interface::text(std::string_view value,Box b,const Font& f,Color c,Align align) {
    if(value.empty())return;
    const auto s=wide(value);const auto color=d2d(c);brush_->SetColor(&color);const auto r=rect(b);
    f->SetTextAlignment(align==Align::left?DWRITE_TEXT_ALIGNMENT_LEADING:align==Align::right?DWRITE_TEXT_ALIGNMENT_TRAILING:DWRITE_TEXT_ALIGNMENT_CENTER);
    d2d_->DrawText(s.c_str(),static_cast<UINT32>(s.size()),f.get(),&r,brush_.get(),D2D1_DRAW_TEXT_OPTIONS_CLIP,DWRITE_MEASURING_MODE_NATURAL);
}
float Interface::measure(std::string_view value,const Font& f) {
    if(value.empty())return 0;
    const std::pair<const IDWriteTextFormat*,std::string> key{f.get(),std::string(value)};
    if(const auto it=measureCache_.find(key);it!=measureCache_.end())return it->second;
    const auto s=wide(value);com_ptr<IDWriteTextLayout> layout;DWRITE_TEXT_METRICS m{};
    if(FAILED(write_->CreateTextLayout(s.c_str(),static_cast<UINT32>(s.size()),f.get(),4000,200,layout.put()))||FAILED(layout->GetMetrics(&m)))return 0;
    const float w=std::ceil(m.widthIncludingTrailingWhitespace);
    if(measureCache_.size()>=256)measureCache_.clear();
    measureCache_.emplace(std::move(key),w);
    return w;
}
const std::string& Interface::clockNow() {
    if(!clockAt_||now_>=clockAt_+1000000||now_<clockAt_){clockCache_=queryClockText();clockAt_=now_?now_:1;}
    return clockCache_;
}
float Interface::glyph(Glyph g,float x,float y,bool draw) {
    const bool letter=g<=Glyph::y,wideShape=g>=Glyph::lb&&g<=Glyph::rt;const float w=wideShape?50.f:34.f;
    if(!draw)return w;
    const Color back=shell.with(.92f);
    if(letter) {
        constexpr Color colors[]={accent,{1,.38f,.34f},{.35f,.72f,1},{1,.82f,.25f}};constexpr const char* names[]={"A","B","X","Y"};
        const auto i=static_cast<unsigned>(g);circle(x+17,y,17,colors[i]);text(names[i],{x,y-17,34,33},strongSmall_,shell,Align::center);
    } else if(wideShape) {
        constexpr const char* names[]={"LB","RB","LT","RT"};const auto i=static_cast<unsigned>(g)-static_cast<unsigned>(Glyph::lb);
        const Box shape{x+1,y-15,w-2,30};const float radius=i<2?6.f:13.f;
        fill(shape,radius,back);stroke(shape,radius,2,muted);text(names[i],{x,y-16,w,31},key_,ink,Align::center);
    } else {
        circle(x+17,y,17,muted);circle(x+17,y,15,back);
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
    fill(b,tileRadius,focus?(dangerous?danger:surface):ink.with(.08f));
    if(!focus)stroke(b,tileRadius,1.5f,ink.with(.12f));
    else focusRing(b,tileRadius);
    text(label,{b.x+20,b.y,b.w-40,b.h-2},item_,ink,Align::center);
}
Box Interface::follow(Box to) {
    if(!placed_){placed_=true;focus_=to;focusMoving_=false;return to;}
    bool moving=false;
    const auto move=[this,&moving](float& at,float target){
        at+=(target-at)*ease_;
        if(std::abs(target-at)<.4f)at=target;else moving=true;
    };
    move(focus_.x,to.x);move(focus_.y,to.y);move(focus_.w,to.w);move(focus_.h,to.h);
    focusMoving_=moving;
    return focus_;
}
Box Interface::followDialog(Box to) {
    if(!dialogPlaced_){dialogPlaced_=true;dialogFocus_=to;return to;}
    const auto move=[this](float& at,float target){
        at+=(target-at)*fastEase_;
        if(std::abs(target-at)<.4f)at=target;
    };
    move(dialogFocus_.x,to.x);move(dialogFocus_.y,to.y);move(dialogFocus_.w,to.w);move(dialogFocus_.h,to.h);
    return dialogFocus_;
}
void Interface::open(Box area,bool slideLeft) {
    const float t=eased(now_,openedAt_,openUs);opening_=t<1;openingTransform_=false;
    if(!opening_)return;
    d2d_->GetTransform(&openTransform_);
    openingTransform_=true;
    D2D1_MATRIX_3X2_F local{{{1,0,0,1,0,0}}};
    if(slideLeft) {
        local.dx=-(1-t)*76.f;
    } else {
        const float s=.95f+.05f*t,cx=area.x+area.w*.5f,cy=area.y+area.h*.5f;
        local=D2D1_MATRIX_3X2_F{{{s,0,0,s,cx*(1-s),cy*(1-s)+(1-t)*18.f}}};
    }
    const auto next=combine(local,openTransform_);
    d2d_->SetTransform(&next);
    D2D1_LAYER_PARAMETERS1 layer{};layer.contentBounds=rect({area.x-100,area.y-100,area.w+200,area.h+200});
    layer.maskAntialiasMode=D2D1_ANTIALIAS_MODE_PER_PRIMITIVE;
    layer.maskTransform=D2D1_MATRIX_3X2_F{{{1,0,0,1,0,0}}};layer.opacity=t;d2d_->PushLayer(&layer,nullptr);
}
void Interface::close() {
    if(opening_){d2d_->PopLayer();opening_=false;}
    if(openingTransform_){d2d_->SetTransform(&openTransform_);openingTransform_=false;}
}
void Interface::beginTransition(std::uint64_t since,std::uint64_t duration,float liftY) {
    const float t=eased(now_,since,duration);transitioning_=t<1;
    if(!transitioning_)return;
    d2d_->GetTransform(&transitionTransform_);
    const D2D1_MATRIX_3X2_F local{{{1,0,0,1,0,(1-t)*liftY}}};
    const auto next=combine(local,transitionTransform_);
    d2d_->SetTransform(&next);
    D2D1_LAYER_PARAMETERS1 layer{};layer.contentBounds=rect({0,0,W,H});
    layer.maskAntialiasMode=D2D1_ANTIALIAS_MODE_PER_PRIMITIVE;
    layer.maskTransform=D2D1_MATRIX_3X2_F{{{1,0,0,1,0,0}}};layer.opacity=.35f+.65f*t;
    d2d_->PushLayer(&layer,nullptr);
}
void Interface::endTransition() {
    if(!transitioning_)return;
    d2d_->PopLayer();
    d2d_->SetTransform(&transitionTransform_);
    transitioning_=false;
}
void Interface::dim(float alpha) {fill({0,0,W,H},0,black.with(alpha*eased(now_,openedAt_,openUs)));}
void Interface::qr(const std::string& value,float x,float y,float size) {
    if(value.empty())return;
    if(value!=qrText_) {
        std::vector<std::uint8_t> code(qrcodegen_BUFFER_LEN_MAX),scratch(qrcodegen_BUFFER_LEN_MAX);
        if(!qrcodegen_encodeText(value.c_str(),scratch.data(),code.data(),qrcodegen_Ecc_MEDIUM,1,40,qrcodegen_Mask_AUTO,true)) {
            qrText_.clear();qrSize_=0;qrModules_.clear();return;
        }
        qrText_=value;qrSize_=qrcodegen_getSize(code.data());
        qrModules_.assign(static_cast<std::size_t>(qrSize_*qrSize_),0);
        for(int j=0;j<qrSize_;++j)for(int i=0;i<qrSize_;++i)
            qrModules_[static_cast<std::size_t>(j*qrSize_+i)]=qrcodegen_getModule(code.data(),i,j)?1:0;
    }
    const int n=qrSize_;if(n<=0)return;
    const float cell=std::floor(size/(n+8)),edge=cell*(n+8);x+=(size-edge)/2;
    shadow({x,y,edge,edge},20,14,.38f);
    fill({x,y,edge,edge},20,{1,1,1});
    stroke({x,y,edge,edge},20,2,accent.with(.35f));
    for(int j=0;j<n;++j)for(int i=0;i<n;) { // runs, so no seams show between modules
        int end=i;while(end<n&&qrModules_[static_cast<std::size_t>(j*n+end)])++end;
        if(end>i)fill({x+(i+4)*cell,y+(j+4)*cell,(end-i)*cell,cell+.5f},0,shell);
        i=end+1;
    }
}
void Interface::busy(float x,float y,float w) {
    const float t=static_cast<float>(now_%1500000)/1500000,s=.5f-.5f*std::cos(t*6.2831853f),part=w*.3f;
    fill({x,y,w,7},3.5f,ink.with(.14f));
    fill({x+(w-part)*s-6,y-2,part+12,11},5.5f,accent.with(.22f));
    fill({x+(w-part)*s,y,part,7},3.5f,accent);
}
ID2D1Bitmap1* Interface::find(const std::string& url,float* opacity) {
    const auto it=art_.find(url);if(it==art_.end())return nullptr;
    it->second.used=now_;if(opacity)*opacity=eased(now_,it->second.added,artFadeUs);return it->second.bitmap.get();
}
void Interface::addArt(const std::string& url,com_ptr<ID2D1Bitmap1> bitmap,const std::vector<std::string>& keep) {
    constexpr std::size_t most=40;
    while(art_.size()>=most) {
        auto oldest=art_.end();
        for(auto it=art_.begin();it!=art_.end();++it)
            if(std::find(keep.begin(),keep.end(),it->first)==keep.end()&&(oldest==art_.end()||it->second.used<oldest->second.used))oldest=it;
        if(oldest==art_.end())break;
        art_.erase(oldest);
    }
    art_[url]={std::move(bitmap),now_,now_};
}
void Interface::trimArt() {art_.clear();}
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
    if(o.quick){
        o.row=ui.quickRow;o.dialog=ui.dialog;o.focus=ui.dialogFocus;o.sync=v.preferences.sync;o.savedStats=v.preferences.stats;o.hdr=v.hdrActive;
        o.remoteEnabled=v.remoteInput.enabled;o.remoteConnected=v.remoteInput.connected;
        std::memcpy(o.remotePin.data(),v.remoteInput.pin.data(),std::min(o.remotePin.size()-1,v.remoteInput.pin.size()));
        std::memcpy(o.remotePeer.data(),v.remoteInput.peerName.data(),std::min(o.remotePeer.size()-1,v.remoteInput.peerName.size()));
    }
    if(o.quick||o.stats){o.fps=v.shownFps;o.rtt=v.rttMs;o.mbps=static_cast<int>(v.receivedMbps*10);}
    return o;
}
bool Interface::overGame(const Snapshot& v,const UiState& ui) noexcept {return !(overlay(v,ui)==Overlay{});}
bool Interface::changed(const Snapshot& v,const UiState& ui,std::uint64_t now) const {
    return !(overlay(v,ui)==drawn_)||(quick_&&(now<openedAt_+openUs+50000||focusMoving_));
}
void Interface::draw(const Snapshot& v,const UiState& ui,std::uint64_t now) {
    opening_=openingTransform_=transitioning_=false;
    // Moves cover the same distance in the same time at 60 and 120 Hz.
    const float ms=last_&&now>last_?std::min(100.f,(now-last_)/1000.f):100.f;
    ease_=1-std::exp(-ms/28);fastEase_=1-std::exp(-ms/22);now_=last_=now;
    drawn_=overlay(v,ui);
    if(v.screen!=lastScreen_){screenAt_=now;lastScreen_=v.screen;if(v.screen!=Screen::streaming){placed_=false;focusMoving_=false;}}
    if((ui.dialog!=dialog_&&ui.dialog!=Dialog::none)||(ui.quickMenu&&!quick_)){openedAt_=now;if(ui.quickMenu&&!quick_){placed_=false;focusMoving_=false;}}
    if(ui.dialog!=dialog_){dialogPlaced_=false;if(ui.quickMenu){placed_=false;focusMoving_=false;}}
    dialog_=ui.dialog;quick_=ui.quickMenu;
    if(v.screen==Screen::streaming) {
        if(!ui.quickMenu){placed_=false;focusMoving_=false;}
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
        placed_=false;focusMoving_=false;place_.clear();
        beginTransition(screenAt_,screenUs,14);
        if(v.screen==Screen::signIn)signIn(v);else message(v);
        endTransition();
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
    if(v.screen==Screen::library)gradient({0,0,W,H},0,shell.with(.72f),shell.with(.97f));
    else gradient({0,0,W,H},0,shell.with(.70f),shell.with(.92f));
}
void Interface::library(const Snapshot& v,const UiState& ui) {
    // Another list or page: the selection appears there instead of flying across the screen.
    if(ui.tab!=lastTab_){tabAt_=now_;lastTab_=ui.tab;}
    const auto place=number(static_cast<int>(ui.tab))+(searching(ui)?"k":"")+number(static_cast<int>(v.page))+(v.catalogLoading?"l":"")+v.searchQuery;
    if(place!=place_){place_=place;placed_=false;scroll_=-1;lastSelected_=~0u;}
    if(!v.catalogLoading)loadingSince_=0;else if(!loadingSince_)loadingSince_=now_;
    topBar(v,ui.tab);
    beginTransition(tabAt_,tabUs,10);
    if(ui.tab==ConsoleTab::settings) {
        shadow(tray,panelRadius,10,.26f);
        fill(tray,panelRadius,panel.with(.92f));
        stroke(tray,panelRadius,1.5f,ink.with(.1f));
    }
    if(ui.tab==ConsoleTab::settings)settings(v,ui.settingRow);
    else if(ui.tab==ConsoleTab::search)search(v,ui);
    else catalog(v,ui);
    endTransition();
    footer(v,ui);
    if(ui.dialog==Dialog::details)details(v,ui.selected,ui.dialogFocus);
    else if(ui.dialog==Dialog::account)account(v,ui.dialogFocus);
}
void Interface::topBar(const Snapshot& v,ConsoleTab selected) {
    constexpr float y=80,tabGap=22;
    constexpr const char* names[]={"My Favorites","My Library","All Games","Search","Settings"};
    constexpr unsigned tabCount=static_cast<unsigned>(std::size(names));
    float widths[tabCount]{},totalW=0;
    for(unsigned i=0;i<tabCount;++i) {
        const auto tab=static_cast<ConsoleTab>(i);const bool on=tab==selected;
        widths[i]=measure(names[i],on?strongSmall_:small_)+44;
        totalW+=widths[i]+(i?tabGap:0);
    }
    const float first=(W-totalW)/2;
    glyph(Glyph::lb,first-66,y,true);glyph(Glyph::rb,first+totalW+16,y,true);
    float xs[tabCount]{},curX=first,targetX=first,targetW=widths[0];
    for(unsigned i=0;i<tabCount;++i) {
        xs[i]=curX;
        if(static_cast<ConsoleTab>(i)==selected){targetX=curX;targetW=widths[i];}
        curX+=widths[i]+tabGap;
    }
    if(!tabPlaced_){tabPlaced_=true;tabLineX_=targetX;tabLineW_=targetW;}
    else {
        tabLineX_+=(targetX-tabLineX_)*fastEase_;if(std::abs(targetX-tabLineX_)<.4f)tabLineX_=targetX;
        tabLineW_+=(targetW-tabLineW_)*fastEase_;if(std::abs(targetW-tabLineW_)<.4f)tabLineW_=targetW;
    }
    fill({tabLineX_-10,y-22,tabLineW_+20,44},10,ink.with(.08f));
    fill({tabLineX_,y+26,tabLineW_,4.5f},2.25f,accent);
    for(unsigned i=0;i<tabCount;++i) {
        const auto tab=static_cast<ConsoleTab>(i);const bool on=tab==selected;
        const auto& type=on?strongSmall_:small_;const auto color=on?ink:muted;
        const float x=xs[i],w=widths[i];
        tabIcon(tab,x+14,y,on?accent:color);
        text(names[i],{x+36,y-20,w-32,38},type,color);
    }

    float x=contentX+glyph(Glyph::view,contentX,y,true)+12;
    text("Account",{x,y-20,200,38},strongSmall_,ink);x+=measure("Account",strongSmall_)+18;
    const auto plan=opennow::planName(v.limits.plan);
    if(!plan.empty()) {
        const bool ultimate=plan=="Ultimate";
        const float maxW=std::max(60.f,first-88-x);
        const float w=std::min(maxW,measure(plan,key_)+24);
        fill({x,y-17,w,34},7,ultimate?accent.with(.16f):ink.with(.12f));
        stroke({x,y-17,w,34},7,1.5f,ultimate?accent.with(.42f):ink.with(.18f));
        text(plan,{x+8,y-18,w-16,34},key_,ultimate?ownedText:ink,Align::center);
    }

    const auto& clock=clockNow();
    const float statusX=first+totalW+80;
    const float clockX=contentX+contentW-std::min(180.f,measure(clock,item_)+4);
    text(clock,{clockX,y-20,contentX+contentW-clockX,38},item_,ink,Align::right);
    if(const auto* r=dataCenter(v)) {
        const auto delay=r->latencyMs?number(static_cast<int>(r->latencyMs))+" ms":"";
        const float delayW=measure(delay,strongSmall_)+4,end=clockX-44;
        if(!clock.empty())line(clockX-22,y-13,clockX-22,y+13,2,ink.with(.22f));
        if(!delay.empty()) {
            const float dotX=end-delayW-12;
            circle(dotX,y,4.5f,latencyColor(static_cast<int>(r->latencyMs)));
            text(delay,{end-delayW,y-20,delayW,38},strongSmall_,ink,Align::right);
            text(r->name,{statusX,y-20,std::max(0.f,dotX-14-statusX),38},small_,muted,Align::right);
        } else {
            text(r->name,{statusX,y-20,std::max(0.f,end-statusX),38},small_,muted,Align::right);
        }
    }
}
void Interface::footer(const Snapshot& v,const UiState& ui) {
    constexpr float y=990;
    line(contentX,954,contentX+contentW,954,1.5f,ink.with(.15f));
    std::vector<Hint> actions;
    if(ui.tab==ConsoleTab::settings) {
        const bool kbmPin=static_cast<opennow::Setting>(ui.settingRow)==opennow::Setting::remoteInput&&v.remoteInput.enabled;
        actions={{{Glyph::a},"Change"},{{Glyph::x},kbmPin?"New PIN":"Measure delay"},{{Glyph::b},"Back"}};
    } else if(searching(ui)) {
        actions={{{Glyph::a},"Type"},{{Glyph::y},"Search"},{{Glyph::x},"Clear"},{{Glyph::b},"Back"}};
    } else if(!v.games.empty()&&!v.catalogLoading) {
        const auto* game=selectedGame(v,ui);
        actions={{{Glyph::a},"Select"},{{Glyph::x},game&&game->favorite?"Unfavorite":"Favorite"}};
        if(ui.tab==ConsoleTab::search)actions.push_back({{Glyph::y},"Edit search"});
        else actions.push_back({{Glyph::y},"Search"});
        std::vector<Glyph> triggers;
        if(ui.tab!=ConsoleTab::favorites) {
            if(v.page)triggers.push_back(Glyph::lt);
            if(v.hasNext)triggers.push_back(Glyph::rt);
        }
        if(!triggers.empty())actions.push_back({triggers,v.page?"Page "+number(static_cast<int>(v.page+1)):"Next page"});
    } else if(!v.catalogLoading) {
        actions={{{Glyph::y},"Search"}}; // the notice itself says what A does
    }
    if(ui.tab!=ConsoleTab::settings)actions.push_back({{Glyph::menu},"Settings"});
    hints(actions,contentX,y);
    text(::picture(v.preferences,v.limits.device),{contentX+contentW-400,y-20,400,38},small_,muted,Align::right);
}
void Interface::tile(const opennow::LibraryItem& game,Box b,float coverHeight,bool showOwned,bool focused,float lift) {
    const bool wideTile=b.w>tileW+1;
    const Box rawArt{b.x,b.y,b.w,wideTile?b.w*9/16:coverHeight};
    // Uniform expansion around the cover center keeps artwork 100% uncropped while giving a crisp lift.
    const float grow=focused?3.5f*lift:0.f;
    const float growY=grow*(rawArt.h/rawArt.w);
    const Box art=inflate(rawArt,grow,growY);
    if(focused)shadow(art,tileRadius,12,.38f*lift);
    else shadow(art,tileRadius,6,.20f);
    const auto& url=wideTile&&!game.hero.empty()?game.hero:game.art;
    float opacity=1;auto* bitmap=find(url,&opacity);if(!bitmap&&wideTile)bitmap=find(game.art,&opacity);
    if(!bitmap||opacity<1) {
        fill(art,tileRadius,surface);text(firstLetter(game.title),{art.x,art.y+(art.h-130)/2,art.w,130},code_,ink.with(.20f),Align::center);
    }
    if(bitmap)artwork(bitmap,art,tileRadius,opacity);
    stroke(art,tileRadius,1.25f,ink.with(focused?.20f:.09f));
    if(game.favorite) {
        const float bx=art.x+art.w-24,by=art.y+24;
        circle(bx,by,15,shell.with(.82f));
        star(bx,by,8.5f,accent,true);
    }
    bool showDot=false;const auto storeText=tileStoreLabel(game,showOwned,showDot);
    const float y=rawArt.y+rawArt.h+(wideTile?12.f:6.f)+(focused?growY*.6f:0.f),h=wideTile?42.f:30.f;
    text(game.title,{b.x+2,y,b.w-4,h},wideTile?title_:strongSmall_,focused?ink:ink.with(.92f));
    if(showDot) {
        circle(b.x+7,y+h+14,4,accent);
        text(storeText,{b.x+18,y+h,b.w-20,28},small_,ownedText);
    } else {
        text(storeText,{b.x+2,y+h,b.w-4,28},small_,muted);
    }
}
void Interface::skeleton(float y,unsigned rows,bool featured,bool compact) {
    if(now_<loadingSince_+skeletonDelayUs)return; // most lists arrive before this would be worth showing
    const unsigned count=rows*consoleGrid::columns-(featured?1:0);
    const float sweep=static_cast<float>(now_%1600000)/1600000*6.2831853f;
    for(unsigned i=0;i<count;++i) {
        const auto c=consoleGrid::cellOf(i,featured);const auto art=artBox(place(i,featured,y,compact),compact);
        const float wave=.5f+.5f*std::sin(sweep-c.col*.55f-c.row*.45f);
        const auto color=ink.with(.045f+.055f*wave*wave);
        fill(art,tileRadius,color);stroke(art,tileRadius,1,ink.with(.06f));
        fill({art.x+2,art.y+art.h+12,art.w*.7f,16},6,color);fill({art.x+2,art.y+art.h+38,art.w*.4f,14},6,color);
    }
}
void Interface::gameGrid(const Snapshot& v,const UiState& ui,bool featured,float y,bool focus,bool compact) {
    const auto count=static_cast<unsigned>(v.games.size());if(!count)return;
    const auto m=gridMetrics(compact);
    const unsigned at=std::min(ui.selected,count-1);const float target=focus?consoleGrid::firstRow(at,featured)*m.rowPitch:0;
    if(scroll_<0)scroll_=target;else {scroll_+=(target-scroll_)*ease_;if(std::abs(target-scroll_)<.4f)scroll_=target;}
    if(focus) {
        if(at!=lastSelected_){lastSelected_=at;tileLift_=0;}
        tileLift_+=(1-tileLift_)*fastEase_;if(1-tileLift_<.01f)tileLift_=1;
    }
    const float shown=(focus?consoleGrid::visibleRows:1)*m.rowPitch;
    const Box view{tray.x+2,y-14,tray.w-4,shown+12};const auto clip=rect(view);
    d2d_->PushAxisAlignedClip(&clip,D2D1_ANTIALIAS_MODE_ALIASED);
    const unsigned rows=consoleGrid::totalRows(count,featured),first=static_cast<unsigned>(scroll_/m.rowPitch);
    // Draw unfocused tiles first, then the focused tile on top so its lift shadow never clips behind neighbors.
    Box focusedBox{};bool drawFocused=false;
    for(unsigned r=first;r<std::min(rows,first+3);++r) {
        if(y+r*m.rowPitch-scroll_>view.y+view.h)break;
        const unsigned start=consoleGrid::rowStart(r,featured);
        for(unsigned i=start,n=consoleGrid::rowLength(r,count,featured);i<start+n;++i) {
            auto b=place(i,featured,y,compact);b.y-=scroll_;
            if(focus&&i==at){focusedBox=b;drawFocused=true;}
            else tile(v.games[i],b,m.coverH,ui.tab!=ConsoleTab::myLibrary,false,0);
        }
    }
    if(drawFocused)tile(v.games[at],focusedBox,m.coverH,ui.tab!=ConsoleTab::myLibrary,true,tileLift_);
    if(focus) {
        const auto raw=artBox(place(at,featured,y,compact),compact);
        const float grow=3.5f*tileLift_,growY=grow*(raw.h/raw.w);
        auto b=follow(inflate(raw,grow,growY));b.y-=scroll_;
        focusRing(b,tileRadius);
    }
    d2d_->PopAxisAlignedClip();
    if(focus&&rows>consoleGrid::visibleRows) { // how far down the list this is
        const float track=shown-16,part=track*consoleGrid::visibleRows/rows,x=tray.x+tray.w-18;
        fill({x,y,4,track},2,ink.with(.08f));fill({x,y+scroll_/(rows*m.rowPitch)*track,4,part},2,accent.with(.55f));
    }
}
void Interface::notice(std::string_view heading,std::string_view body,const std::vector<Hint>& actions,float y) {
    constexpr float w=900,x=(W-w)/2;
    text(heading,{x,y,w,56},headline_,ink,Align::center);text(body,{x,y+66,w,100},body_,muted,Align::center);hints(actions,W/2,y+190,Align::center);
}
void Interface::catalog(const Snapshot& v,const UiState& ui) {
    const bool favs=ui.tab==ConsoleTab::favorites,mine=ui.tab==ConsoleTab::myLibrary;
    if(v.catalogLoading)skeleton(gridY,2,!favs);
    else if(v.catalogFailed)notice(favs?"Could not load favorites":"Could not load games",sentence(v.message),{{{Glyph::a},"Try again"}},420);
    else if(!v.games.empty())gameGrid(v,ui,featuredGrid(v,ui),gridY,true);
    else if(favs)notice("No favorites yet","Favorites from your GeForce NOW account appear here. Press X on any game to add or remove it.",{{{Glyph::a},"My Library"}},400);
    else if(mine)notice("No games in your library yet","Games you own appear here once their store is linked to your GeForce NOW account. You can also look through everything GeForce NOW offers.",{{{Glyph::a},"All Games"}},400);
    else notice("No games here","GeForce NOW did not list any games.",{},420);
}
void Interface::search(const Snapshot& v,const UiState& ui) {
    const auto quoted="\""+v.searchQuery+"\"";
    const Box field{contentX,132,contentW,58};
    const bool barFocused=!ui.searchOnResults;
    fill(field,panelRadius,panel.with(.92f));
    stroke(field,panelRadius,2.f,barFocused?accent.with(.65f):ink.with(.14f));
    if(barFocused)focusRing(follow(field),panelRadius);
    tabIcon(ConsoleTab::search,field.x+30,field.y+field.h/2,barFocused?accent:muted);
    const auto& typed=ui.searchInput;const float textX=field.x+58;
    const std::string rightTag=ui.keyboardOpen?"Xbox keyboard active":barFocused?"Press A to type with Xbox keyboard":"Press Y to edit search";
    const float tagW=measure(rightTag,small_)+28;
    if(typed.empty())text("Search GeForce NOW games...",{textX,field.y,field.w-tagW-84,field.h-2},label_,muted);
    else text(typed,{textX,field.y,field.w-tagW-84,field.h-2},item_,ink);
    if((barFocused||ui.keyboardOpen)&&now_/530000%2==0)
        fill({textX+(typed.empty()?0:std::min(field.w-tagW-90,measure(typed,item_)+4)),field.y+14,3,30},1.5f,accent);
    text(rightTag,{field.x+field.w-tagW-18,field.y,tagW,field.h-2},small_,ui.keyboardOpen?accent:muted,Align::right);
    if(v.catalogLoading) {
        skeleton(resultsY,2,false,true);
    } else if(v.catalogFailed) {
        notice("Could not search",sentence(v.message),{{{Glyph::y},"Try again"}},460);
    } else if(!v.games.empty()) {
        gameGrid(v,ui,false,resultsY,ui.searchOnResults,true);
    } else if(!v.searchQuery.empty()) {
        notice("Nothing found for "+quoted,"Check the spelling, or press A to try a shorter name.",{{{Glyph::a},"Edit search"}},460);
    } else {
        notice("Find any game on GeForce NOW","Press A to open the Xbox keyboard and search across every store. Press X on any result to add it to My Favorites.",{{{Glyph::a},"Open Xbox keyboard"}},440);
    }
}
void Interface::settings(const Snapshot& v,unsigned selected) {
    constexpr float rowH=45,listW=1072;
    auto rows=opennow::settingRows(v.preferences,v.limits,v.regions);
    const auto kbmIndex=static_cast<std::size_t>(opennow::Setting::remoteInput);
    if(kbmIndex<rows.size()&&v.remoteInput.enabled) {
        if(v.remoteInput.connected)rows[kbmIndex].value="On · "+v.remoteInput.peerName;
        else if(!v.remoteInput.pin.empty())rows[kbmIndex].value="On · PIN "+v.remoteInput.pin;
    }
    const auto heading=[](unsigned row)->const char*{return row==static_cast<unsigned>(opennow::Setting::preset)?"Picture":row==static_cast<unsigned>(opennow::Setting::sync)?"While playing":row==static_cast<unsigned>(opennow::Setting::deadzone)?"Controller & input":nullptr;};
    std::vector<float> at;float y=132;
    for(unsigned i=0;i<rows.size();++i){if(heading(i))y+=38.f;at.push_back(y);y+=rowH;}
    const auto focus=follow({contentX,at[std::min<std::size_t>(selected,at.size()-1)],listW,rowH-4});
    fill(focus,tileRadius,ink.with(.11f));focusRing(focus,tileRadius);
    for(unsigned i=0;i<rows.size();++i) {
        if(const char* name=heading(i))text(name,{contentX+20,at[i]-33,600,30},strongSmall_,accent.with(.85f));
        const bool on=i==selected;const float middle=at[i]+rowH/2-2,end=contentX+listW-(on?56.f:20.f);
        text(rows[i].name,{contentX+20,at[i],380,rowH-6},on?item_:label_,ink);
        text(rows[i].value,{contentX+410,at[i],end-contentX-410,rowH-6},on?item_:label_,on?ink:muted,Align::right);
        if(on){const float w=std::min(end-contentX-410,measure(rows[i].value,item_));chevron(end-w-28,middle,-1,accent);chevron(end+28,middle,1,accent);}
    }
    constexpr float cardX=1232,cardW=contentX+contentW-cardX;
    const Box infoCard{cardX,154,cardW,760};
    fill(infoCard,panelRadius,card.with(.72f));stroke(infoCard,panelRadius,1.5f,ink.with(.1f));
    constexpr float x=cardX+28,w=cardW-56;const auto setting=static_cast<opennow::Setting>(selected);
    text(rows[std::min<std::size_t>(selected,rows.size()-1)].name,{x,180,w,46},title_,ink);
    text(opennow::settingHelp(setting,v.preferences,v.limits),{x,234,w,150},body_,ink);
    if(setting==opennow::Setting::remoteInput&&v.remoteInput.enabled) {
        const Box pinBox{x,392,w,106};
        fill(pinBox,12,accent.with(.11f));stroke(pinBox,12,1.5f,accent.with(.42f));
        if(v.remoteInput.connected) {
            circle(x+22,425,5.f,accent);
            text("Connected · "+v.remoteInput.peerName,{x+38,402,w-54,44},title_,ink);
            text("Encrypted local UDP · Press X for a new PIN",{x+20,452,w-40,34},small_,muted);
        } else {
            text("PIN  "+v.remoteInput.pin,{x+20,400,w-40,48},headline_,accent);
            text("Waiting for xnow-kbm on UDP "+number(v.remoteInput.port?v.remoteInput.port:opennow::lan::defaultPort),{x+20,454,w-40,34},small_,muted);
        }
    } else {
        text(opennow::appliesInGame(setting)?"Changes right away, even during a game.":"Applies to the next game you start.",{x,438,w,64},note_,ownedText);
    }
    line(x,516,x+w,516,1.5f,ink.with(.14f));
    float factY=534;const auto fact=[&](const char* name,const std::string& value) {
        if(value.empty())return;text(name,{x,factY,170,36},small_,muted);text(value,{x+174,factY,w-174,36},small_,ink);factY+=41;
    };
    const auto& plan=v.limits.plan;const auto& device=v.limits.device;
    fact("Console",opennow::consoleName(device.console));
    fact("HDMI output",output(device));
    fact("120 Hz modes",device.display4k120?"Up to 4K":device.display120?"Below 4K":"Not reported by Xbox");
    fact("HDR10",device.outputHdr?"Active":device.displayHdr?"Supported":"Not reported by Xbox");
    fact("Membership",opennow::planName(plan));
    if(plan.loaded)fact("Play time",plan.unlimited?"Unlimited":plan.remainingMinutes>=0?number(plan.remainingMinutes/60)+" h "+number(plan.remainingMinutes%60)+" min left":"");
    const auto* region=dataCenter(v);
    fact("Data center",v.measuring?"Measuring delay...":region?region->name+(region->latencyMs?", "+number(static_cast<int>(region->latencyMs))+" ms":""):v.preferences.region.empty()?"Chosen by NVIDIA":v.preferences.region);
    fact("Network KBM",!v.remoteInput.enabled?"Off":v.remoteInput.connected?"Connected ("+v.remoteInput.peerName+")":"PIN "+v.remoteInput.pin);
}
void Interface::details(const Snapshot& v,unsigned selected,unsigned storeFocus) {
    if(selected>=v.games.size())return;
    const auto& game=v.games[selected];
    std::vector<opennow::StoreVariant> stores=game.stores;
    if(stores.empty())stores.push_back({selected,"",game.store,game.owned,false});
    const unsigned active=std::min<unsigned>(storeFocus,static_cast<unsigned>(stores.size())-1);
    constexpr float edge=16,w=1120,artW=w-2*edge,artH=artW*9/16,h=edge+artH+246,x=(W-w)/2,y=(H-h)/2,inner=w-96,below=y+edge+artH;
    dim(.72f);open({x,y,w,h});
    shadow({x,y,w,h},panelRadius,16,.48f);
    fill({x,y,w,h},panelRadius,panel);stroke({x,y,w,h},panelRadius,1.5f,ink.with(.16f));
    const Box art{x+edge,y+edge,artW,artH};float opacity=1;auto* bitmap=find(game.hero.empty()?game.art:game.hero,&opacity);
    if(!bitmap)bitmap=find(game.art,&opacity);
    if(!bitmap||opacity<1)fill(art,tileRadius,surface);
    if(bitmap)artwork(bitmap,art,tileRadius,opacity);
    if(game.favorite)star(x+w-62,below+42,14,accent,true);
    text(game.title,{x+48,below+16,inner-(game.favorite?48.f:0.f),54},headline_,ink);
    text(stores.size()>1?"Choose store to launch from":"Store",{x+48,below+72,420,30},small_,muted);
    text("Plays in "+::picture(v.preferences,v.limits.device)+", up to "+number(v.preferences.mbps)+" Mb/s",{x+48,below+72,inner,30},small_,muted,Align::right);
    constexpr float pillGap=14,pillH=52,pillY=110;
    std::vector<float> widths;widths.reserve(stores.size());float totalW=0;
    for(const auto& s:stores) {
        const float pw=std::max(132.f,measure(s.store,item_)+(s.owned?60.f:44.f));
        widths.push_back(pw);totalW+=pw;
    }
    const float gaps=pillGap*static_cast<float>(stores.size()-1);
    const float fitScale=totalW+gaps>inner?(inner-gaps)/totalW:1.f;
    std::vector<Box> pills;pills.reserve(stores.size());
    float px=x+48;
    for(std::size_t i=0;i<stores.size();++i) {
        const float pw=widths[i]*fitScale;
        pills.push_back({px,below+pillY,pw,pillH});
        px+=pw+pillGap;
    }
    const Box focus=followDialog(pills[active]);
    fill(focus,10,accent.with(.16f));
    for(std::size_t i=0;i<stores.size();++i) {
        const Box b=pills[i];const bool on=i==active;const auto& s=stores[i];
        if(!on){fill(b,10,ink.with(.06f));stroke(b,10,1.5f,ink.with(.13f));}
        if(s.owned) {
            circle(b.x+20,b.y+b.h/2,4.5f,accent);
            text(s.store,{b.x+34,b.y,b.w-48,b.h-2},on?item_:label_,on?ink:ink.with(.84f),Align::left);
        } else {
            text(s.store,{b.x+16,b.y,b.w-32,b.h-2},on?item_:label_,on?ink:muted,Align::center);
        }
    }
    focusRing(focus,10);
    line(x+48,below+178,x+w-48,below+178,1.5f,ink.with(.12f));
    const auto& chosen=stores[active];
    if(chosen.owned) {
        circle(x+55,below+210,4.5f,accent);
        text("Owned on "+chosen.store,{x+68,below+190,620,40},small_,ownedText);
    } else {
        text("Requires ownership on "+chosen.store,{x+48,below+190,620,40},small_,muted);
    }
    hints({{{Glyph::a},"Play"},{{Glyph::y},game.favorite?"Unfavorite":"Favorite"},{{Glyph::b},"Back"}},x+w-48,below+210,Align::right);
    close();
}
void Interface::account(const Snapshot& v,unsigned focus) {
    constexpr float w=760,h=400,x=(W-w)/2,y=(H-h)/2,inner=w-96;
    dim(.72f);open({x,y,w,h});
    shadow({x,y,w,h},panelRadius,16,.48f);
    fill({x,y,w,h},panelRadius,panel);stroke({x,y,w,h},panelRadius,1.5f,ink.with(.16f));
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
    const float w=measure(line,strongSmall_)+52;
    fill({left,top,w,42},10,shell.with(.86f));
    stroke({left,top,w,42},10,1.25f,ink.with(.16f));
    circle(left+18,top+21,4.5f,latencyColor(v.rttMs));
    text(line,{left+34,top,w-34,40},strongSmall_,ink);
}
void Interface::quickMenu(const Snapshot& v,const UiState& ui) {
    // The guide reaches the edge of the TV. Its controls stay inside the safe area.
    constexpr float w=640,h=bottom-top,x=left,y=top,inner=w-80;
    constexpr Box guide{0,0,x+w,H};
    dim(.36f);
    open(guide,true);
    fill(guide,0,panel.with(.96f));
    line(x+w,0,x+w,H,2,ink.with(.14f));
    fill({x+40,y+38,6,40},3,accent);
    text(v.title.empty()?"Quick Menu":v.title,{x+64,y+32,inner-24,52},title_,ink);
    char value[32];const auto metric=[&](unsigned i,const char* name,Color dot) {
        const float colW=(inner-14)/2,mx=x+40+(i%2)*(colW+14),my=y+108+(i/2)*96.f;
        const Box box{mx,my,colW,84};
        fill(box,10,card.with(.85f));stroke(box,10,1,ink.with(.09f));
        if(dot.a>0){circle(mx+18,my+24,4,dot);text(name,{mx+30,my+8,colW-38,32},small_,muted);}
        else text(name,{mx+14,my+8,colW-24,32},small_,muted);
        text(value,{mx+14,my+36,colW-24,42},title_,ink);
    };
    const auto number=[&](const char* format,double n,bool known){if(known)std::snprintf(value,sizeof(value),format,n);else std::snprintf(value,sizeof(value),"Measuring");};
    number("%.0f ms",v.rttMs,v.rttMs>=0);metric(0,"Network delay",v.rttMs>=0?latencyColor(v.rttMs):Color{0,0,0,0});
    const unsigned here=v.queueUs+v.decodeUs+v.renderUs;number("%.1f ms",here/1000.0,here>0);metric(1,"Console delay",{0,0,0,0});
    number("%.0f FPS",v.shownFps,v.shownFps>=0);metric(2,"Frame rate",v.shownFps>=0?accent:Color{0,0,0,0});
    number("%.0f Mb/s",v.receivedMbps,v.receivedMbps>=0);metric(3,"Bitrate",{0,0,0,0});
    line(x+40,y+318,x+w-40,y+318,1.5f,ink.with(.14f));
    if(ui.dialog==Dialog::endGame) {
        text("End this game?",{x+40,y+346,inner,52},title_,ink);
        text("Anything the game has not saved yet is lost.",{x+40,y+402,inner,70},body_,muted);
        button({x+40,y+490,inner,68},"Keep playing",ui.dialogFocus==0);button({x+40,y+572,inner,68},"End game",ui.dialogFocus==1,true);
        hints({{{Glyph::a},"Select"},{{Glyph::b},"Back"}},x+40,y+h-50);
    } else {
        const std::string kbmValue=!v.preferences.remoteInput?"Off":v.remoteInput.connected?"Connected":!v.remoteInput.pin.empty()?"PIN "+v.remoteInput.pin:"On";
        constexpr const char* names[]={"Resume","Stream statistics","Display sync","Network KBM","End game"};
        const std::string values[]={"",v.preferences.stats?"Shown":"Hidden",opennow::syncModeName(v.preferences.sync),kbmValue,""};
        constexpr float rowY0=334,rowPitch=66,rowH=58;
        const unsigned rowCount=static_cast<unsigned>(QuickRow::count);
        const Box activeBox=follow({x+24,y+rowY0+std::min(ui.quickRow,rowCount-1)*rowPitch,w-48,rowH});
        fill(activeBox,tileRadius,ink.with(.11f));focusRing(activeBox,tileRadius);
        for(unsigned i=0;i<rowCount;++i) {
            const Box b{x+24,y+rowY0+i*rowPitch,w-48,rowH};const bool on=ui.quickRow==i;
            text(names[i],{b.x+18,b.y,240,b.h-2},on?item_:label_,ink);
            const float inset=on?48.f:18.f;
            text(values[i],{b.x+260,b.y,b.w-260-inset,b.h-2},on?item_:label_,on?ink:muted,Align::right);
            if(on&&!values[i].empty()) {
                const float end=b.x+b.w-inset;
                chevron(end-measure(values[i],item_)-24,b.y+b.h/2,-1,accent);
                chevron(end+24,b.y+b.h/2,1,accent);
            }
        }
        const auto focusedRow=static_cast<QuickRow>(ui.quickRow);
        if(focusedRow==QuickRow::sync) {
            text(opennow::settingHelp(opennow::Setting::sync,v.preferences,v.limits),{x+42,y+676,inner,130},note_,muted);
        } else if(v.remoteInput.enabled) {
            const Box pinBox{x+40,y+676,inner,116};
            fill(pinBox,12,accent.with(.11f));stroke(pinBox,12,1.5f,accent.with(.42f));
            if(v.remoteInput.connected) {
                circle(x+62,y+710,5.f,accent);
                text("KBM · "+v.remoteInput.peerName,{x+78,y+688,inner-54,42},title_,ink);
                text("Encrypted local UDP · Press X for a new PIN",{x+60,y+738,inner-40,34},small_,muted);
            } else {
                text("KBM PIN  "+v.remoteInput.pin,{x+60,y+684,inner-40,48},headline_,accent);
                text("Run xnow-kbm on your computer (UDP "+std::to_string(v.remoteInput.port?v.remoteInput.port:opennow::lan::defaultPort)+")",{x+60,y+740,inner-40,34},small_,muted);
            }
        } else if(focusedRow==QuickRow::remoteInput) {
            text("Use a keyboard and mouse from a nearby computer over encrypted local UDP.",{x+42,y+676,inner,120},note_,muted);
        }
        const auto stream=(v.streamHeight==2160?"4K":std::to_string(v.streamHeight)+"p")+" at "+std::to_string(v.streamFps)+" FPS"+(v.hdrActive?" HDR":"");
        if(v.streamHeight)text("Stream    "+stream,{x+42,y+816,inner,40},small_,ink);
        text("HDMI       "+output(v.limits.device),{x+42,y+858,inner,40},small_,muted);
        std::vector<Hint> qHints{{{Glyph::a},"Select"}};
        if(focusedRow==QuickRow::remoteInput&&v.remoteInput.enabled)qHints.push_back({{Glyph::x},"New PIN"});
        qHints.push_back({{Glyph::b},"Back to the game"});
        hints(qHints,x+40,y+h-50);
    }
    close();
}
void Interface::pill(std::string_view label,float progress) {
    const float w=measure(label,strongSmall_)+64,h=progress<0?54.f:66.f,x=(W-w)/2;
    shadow({x,top,w,h},16,10,.35f);
    fill({x,top,w,h},16,shell.with(.90f));
    stroke({x,top,w,h},16,1.5f,ink.with(.16f));
    text(label,{x,top,w,52},strongSmall_,ink,Align::center);
    if(progress>=0){fill({x+32,top+50,w-64,6},3,ink.with(.2f));fill({x+32,top+50,std::max(6.f,(w-64)*std::min(1.f,progress)),6},3,warn);}
}
