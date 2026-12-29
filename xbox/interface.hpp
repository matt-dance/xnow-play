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
#include <utility>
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
    void hidden() noexcept {drawn_={};last_=0;quick_=false;placed_=false;focusMoving_=false;} // a frame went out without calling draw()
    // Artwork this screen uses, most important first, then what is one move away.
    std::vector<std::string> artwork(const opennow::Snapshot&,const UiState&) const;
    bool hasArt(const std::string& url) const {return art_.contains(url);}
    void addArt(const std::string& url,winrt::com_ptr<ID2D1Bitmap1>,const std::vector<std::string>& keep);
    void trimArt();   // frees cover bitmaps while keeping the active backdrop for ending screens
    void forgetArt(); // frees every cached bitmap, including backdrops
private:
    enum class Glyph {a,b,x,y,lb,rb,lt,rt,view,menu};
    enum class Align {left,center,right};
    struct Hint {std::vector<Glyph> glyphs;std::string label;};
    struct Art {winrt::com_ptr<ID2D1Bitmap1> bitmap;std::uint64_t added=0,used=0;};
    struct Overlay {
        bool stats=false,savedStats=false,connecting=false,quick=false,hdr=false,remoteEnabled=false,remoteConnected=false;
        unsigned row=0;Dialog dialog=Dialog::none;unsigned focus=0;int hold=0;
        int fps=0,rtt=0,mbps=0;opennow::SyncMode sync{};
        std::array<char,8> remotePin{};std::array<char,32> remotePeer{};
        bool operator==(const Overlay&) const=default;
    };
    using Font=winrt::com_ptr<IDWriteTextFormat>;
    static Overlay overlay(const opennow::Snapshot&,const UiState&) noexcept;
    Font font(float size,bool strong,bool wrap=false);
    // Drawing
    void fill(Box,float radius,Color);
    void stroke(Box,float radius,float thickness,Color);
    void shadow(Box,float radius,float spread=10,float alpha=.32f);
    void gradient(Box,float radius,Color top,Color bottom,float start=0); // starts this far down the box
    void picture(ID2D1Bitmap1*,Box,float radius,float opacity); // fills the box, cropping what does not fit
    void artwork(ID2D1Bitmap1*,Box,float radius,float opacity); // never crops
    void circle(float x,float y,float radius,Color);
    void line(float x1,float y1,float x2,float y2,float thickness,Color);
    void chevron(float x,float y,int direction,Color);
    void star(float x,float y,float radius,Color,bool filled=true);
    void tabIcon(ConsoleTab,float x,float y,Color);
    void focusRing(Box,float radius);
    void text(std::string_view,Box,const Font&,Color,Align=Align::left);
    float measure(std::string_view,const Font&);
    const std::string& clockNow();
    float glyph(Glyph,float x,float centerY,bool draw);
    float hints(const std::vector<Hint>&,float x,float centerY,Align=Align::left); // returns the width
    void button(Box,std::string_view,bool focus,bool danger=false);
    Box follow(Box target); // moves the selection there smoothly
    Box followDialog(Box target);
    void open(Box,bool slideLeft=false); // starts a panel's entrance, matched by close()
    void close();
    void beginTransition(std::uint64_t since,std::uint64_t duration,float liftY);
    void endTransition();
    void dim(float alpha);
    void qr(const std::string&,float x,float y,float size);
    void busy(float x,float y,float w);
    ID2D1Bitmap1* find(const std::string& url,float* opacity=nullptr);
    // Screens
    void backdrop(const opennow::Snapshot&,const UiState&);
    void library(const opennow::Snapshot&,const UiState&);
    void topBar(const opennow::Snapshot&,ConsoleTab);
    void footer(const opennow::Snapshot&,const UiState&);
    void tile(const opennow::LibraryItem&,Box,float coverHeight,bool showOwned,bool focused,float lift);
    void skeleton(float y,unsigned rows,bool featured,bool compact=false);
    void gameGrid(const opennow::Snapshot&,const UiState&,bool featured,float y,bool focus,bool compact=false);
    void pill(std::string_view,float progress);
    void catalog(const opennow::Snapshot&,const UiState&);
    void search(const opennow::Snapshot&,const UiState&);
    void settings(const opennow::Snapshot&,unsigned row);
    void notice(std::string_view title,std::string_view body,const std::vector<Hint>&,float centerY);
    void details(const opennow::Snapshot&,unsigned selected,unsigned storeFocus);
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
    std::map<std::pair<const IDWriteTextFormat*,std::string>,float> measureCache_;
    std::string clockCache_;std::uint64_t clockAt_=0;
    std::string qrText_;int qrSize_=0;std::vector<std::uint8_t> qrModules_;
    // Motion
    std::uint64_t now_=0,last_=0,loadingSince_=0,openedAt_=0,backdropAt_=0,tabAt_=0,screenAt_=0;
    float ease_=1,fastEase_=1,scroll_=-1,tabLineX_=0,tabLineW_=0,tileLift_=1;
    bool placed_=false,dialogPlaced_=false,tabPlaced_=false,focusMoving_=false,opening_=false,openingTransform_=false,transitioning_=false;
    D2D1_MATRIX_3X2_F openTransform_{},transitionTransform_{};
    Box focus_{},dialogFocus_{};
    std::string place_;
    ConsoleTab lastTab_=ConsoleTab::myLibrary;
    opennow::Screen lastScreen_=opennow::Screen::starting;
    unsigned lastSelected_=~0u;
    Dialog dialog_=Dialog::none;bool quick_=false;
    winrt::com_ptr<ID2D1Bitmap1> backdrop_,previousBackdrop_;std::string backdropUrl_;
    Overlay drawn_;
};
