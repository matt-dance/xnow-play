// SPDX-License-Identifier: GPL-3.0-or-later
// Everything drawn over or instead of the game: menus, the Quick Menu and the statistics line. It only needs a
// Direct2D context, so tests/ui_shots.cpp draws the same screens on a PC. UI thread only.
#pragma once
#include <windows.h> // first: it renames DrawText
#include "app.hpp"
#include "ui_state.hpp"
#include <array>
#include <cstdint>
#include <d2d1_3.h>
#include <dwrite_3.h>
#include <map>
#include <string>
#include <string_view>
#include <vector>
#include <winrt/base.h>
struct Color {
    float r=0,g=0,b=0,a=1;
    constexpr Color with(float alpha) const noexcept {return {r,g,b,alpha};}
    bool operator==(const Color&) const=default;
};
struct Box {float x=0,y=0,w=0,h=0;bool operator==(const Box&) const=default;};
class Interface {
public:
    static constexpr float width=1920,height=1080; // the grid everything is laid out on
    Interface(ID2D1DeviceContext*,IDWriteFactory*);
    // Call between BeginDraw and EndDraw, with a transform from the grid to the target.
    void draw(const opennow::Snapshot&,const UiState&,std::uint64_t nowUs);
    // Over a game, true when draw() would show something, and when that differs from what it last drew.
    static bool overGame(const opennow::Snapshot&,const UiState&) noexcept;
    bool changed(const opennow::Snapshot&,const UiState&,std::uint64_t nowUs) const;
    void hidden() noexcept {drawn_={};last_=0;quick_=false;} // a frame went out without calling draw()
    // Artwork this screen uses, most important first, then what is one move away.
    std::vector<std::string> artwork(const opennow::Snapshot&,const UiState&) const;
    bool hasArt(const std::string& url) const {return art_.contains(url);}
    void addArt(const std::string& url,winrt::com_ptr<ID2D1Bitmap1>,const std::vector<std::string>& keep);
    void forgetArt();
private:
    enum class Glyph {a,b,x,y,lb,rb,lt,rt,view,menu};
    enum class Align {left,center,right};
    struct Hint {std::vector<Glyph> glyphs;std::string label;};
    struct Art {winrt::com_ptr<ID2D1Bitmap1> bitmap;std::uint64_t added=0,used=0;};
    struct Overlay {
        bool stats=false,savedStats=false,connecting=false,quick=false;unsigned row=0;Dialog dialog=Dialog::none;unsigned focus=0;int hold=0;
        int fps=0,rtt=0,mbps=0;opennow::SyncMode sync{};
        bool operator==(const Overlay&) const=default;
    };
    using Font=winrt::com_ptr<IDWriteTextFormat>;
    static Overlay overlay(const opennow::Snapshot&,const UiState&) noexcept;
    Font font(float size,bool strong,bool wrap=false);
    // Drawing
    void fill(Box,float radius,Color);
    void stroke(Box,float radius,float thickness,Color);
    void gradient(Box,float radius,Color top,Color bottom,float start=0); // starts this far down the box
    void picture(ID2D1Bitmap1*,Box,float radius,float opacity); // fills the box, cropping what does not fit
    void artwork(ID2D1Bitmap1*,Box,float radius,float opacity); // never crops
    void circle(float x,float y,float radius,Color);
    void line(float x1,float y1,float x2,float y2,float thickness,Color);
    void chevron(float x,float y,int direction,Color);
    void tabIcon(ConsoleTab,float x,float y,Color);
    void focusRing(Box,float radius);
    void text(std::string_view,Box,const Font&,Color,Align=Align::left);
    float measure(std::string_view,const Font&);
    float glyph(Glyph,float x,float centerY,bool draw);
    float hints(const std::vector<Hint>&,float x,float centerY,Align=Align::left); // returns the width
    void button(Box,std::string_view,bool focus,bool danger=false);
    Box follow(Box target); // moves the selection there smoothly
    void open(Box);         // starts a panel's entrance, matched by close()
    void close();
    void dim(float alpha);
    void qr(const std::string&,float x,float y,float size);
    void busy(float x,float y,float w);
    ID2D1Bitmap1* find(const std::string& url,float* opacity=nullptr);
    // Screens
    void backdrop(const opennow::Snapshot&,const UiState&);
    void library(const opennow::Snapshot&,const UiState&);
    void topBar(const opennow::Snapshot&,ConsoleTab);
    void footer(const opennow::Snapshot&,const UiState&);
    void tile(const opennow::LibraryItem&,Box,bool showOwned);
    void skeleton(float y,unsigned rows,bool featured);
    void gameGrid(const opennow::Snapshot&,const UiState&,bool featured,float y,bool focus);
    void pill(std::string_view,float progress);
    void catalog(const opennow::Snapshot&,const UiState&);
    void search(const opennow::Snapshot&,const UiState&);
    void settings(const opennow::Snapshot&,unsigned row);
    void notice(std::string_view title,std::string_view body,const std::vector<Hint>&,float centerY);
    void details(const opennow::Snapshot&,unsigned selected);
    void account(const opennow::Snapshot&,unsigned focus);
    void message(const opennow::Snapshot&);
    void signIn(const opennow::Snapshot&);
    void statistics(const opennow::Snapshot&);
    void quickMenu(const opennow::Snapshot&,const UiState&);
    winrt::com_ptr<ID2D1Factory> factory_;
    winrt::com_ptr<ID2D1DeviceContext> d2d_;winrt::com_ptr<IDWriteFactory> write_;
    winrt::com_ptr<ID2D1SolidColorBrush> brush_;winrt::com_ptr<ID2D1BitmapBrush1> pictureBrush_;
    winrt::com_ptr<ID2D1StrokeStyle> round_;
    std::map<std::array<float,9>,winrt::com_ptr<ID2D1LinearGradientBrush>> gradients_;
    Font large_,headline_,title_,item_,label_,small_,strongSmall_,key_,body_,note_,code_;
    std::map<std::string,Art> art_;
    // Motion
    std::uint64_t now_=0,last_=0,loadingSince_=0,openedAt_=0,backdropAt_=0;
    float ease_=1,scroll_=0;bool placed_=false,opening_=false;Box focus_{};
    std::string place_;Dialog dialog_=Dialog::none;bool quick_=false;
    winrt::com_ptr<ID2D1Bitmap1> backdrop_,previousBackdrop_;std::string backdropUrl_;
    Overlay drawn_;
};
