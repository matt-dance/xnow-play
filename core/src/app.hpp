// SPDX-License-Identifier: GPL-3.0-or-later
// Sign-in, library, launch and stream lifecycle on one worker thread. Front ends draw snapshot()
// and post commands; they never touch the network.
#pragma once
#include "cloud.hpp"
#include "gfn.hpp"
#include "input/gamepad.hpp"
#include "input/input_queue.hpp"
#include "input/lan_input.hpp"
#include "input/rumble.hpp"
#include "preferences.hpp"
#include "stream/media.hpp"
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>
namespace opennow {
enum class Screen { starting, signIn, loading, library, launching, streaming, ending, error };
enum class CatalogMode { favorites, library, browse, search };
struct StoreVariant {
    unsigned catalogIndex=0;
    std::string id;
    std::string store;
    bool owned=false;
    bool supportsPersistence=false;
    bool selected=false;
    bool operator==(const StoreVariant&) const=default;
};
struct LibraryItem {
    std::string title,store,art,hero;
    bool owned=false;
    bool favorite=false;
    std::vector<StoreVariant> stores;
    std::string appId;
    bool operator==(const LibraryItem&) const=default;
};
struct Snapshot {
    Screen screen=Screen::starting;
    std::string message;                 // one line for the user
    std::string code,url,qrUrl;          // signIn
    unsigned expiresIn=0;
    CatalogMode catalogMode=CatalogMode::library;
    std::string searchQuery;
    bool catalogLoading=false;           // set from the request, so old games can never be picked for new ones
    bool catalogFailed=false;            // message says why; refresh() tries again
    std::vector<LibraryItem> games;      // favorites / library / browse / search; empty while loading or streaming
    unsigned favoriteCount=0;
    unsigned page=0;bool hasNext=false;
    std::string title;                   // launching, streaming
    int queuePosition=-1;
    std::string stats;                   // streaming
    int rttMs=-1,shownFps=-1;            // streaming; -1 until measured
    double receivedMbps=-1;
    unsigned queueUs=0,decodeUs=0,renderUs=0;
    int streamHeight=0,streamFps=0;      // what NVIDIA accepted
    bool streamHdr=false,hdrActive=false;
    bool inputReady=false,signedIn=false,canSignOut=false;
    Preferences preferences;Limits limits;    // the plan inside limits is empty until NVIDIA reports it
    std::vector<Region> regions;bool measuring=false;
    lan::Status remoteInput;
};
class App {
public:
    App(VideoSink&,AudioSink&,const Device&);
    // Alternative transport and monotonic clock for offline lifecycle tests.
    struct Services {
        Request request=nullptr;
        void* context=nullptr;
        std::uint64_t (*clockUs)(void*)=nullptr;
        std::uint16_t lanInputPort=lan::defaultPort;
    };
    App(VideoSink&,AudioSink&,const Device&,Services);
    ~App();                              // same as shutdown()
    App(const App&)=delete;
    App& operator=(const App&)=delete;
    void start();
    Snapshot snapshot() const;
    void signIn();
    void signOut();
    void launch(unsigned index,const LibraryItem& expected,unsigned storeIndex=0); // ignored unless the catalog still has it there
    void toggleFavorite(const LibraryItem&);
    void page(int direction);
    void setCatalogMode(CatalogMode);
    void search(const std::string& query);
    void refresh();
    void setPreferences(const Preferences&); // saved at once; picture settings apply to the next game
    void setDevice(const Device&);         // updates live HDMI/HDR capabilities from the front end
    void measureRegions();               // refreshes the data centers and their delay, up to 12 seconds
    void back();                         // leave the queue, the stream or an error
    // Pauses local media/sockets for OS background suspend WITHOUT ending the cloud game session.
    void suspend();
    // Resumes the worker and reconnects automatically if a cloud game was running before suspend.
    void resume();
    void input(const GamepadState&) noexcept;
    // Controls whether keyboard & mouse events (LAN or local) reach the running game.
    void setStreamingInput(bool enabled) noexcept;
    void mouseMove(int dx,int dy) noexcept;
    void mouseButton(std::uint8_t button,bool down) noexcept;
    void mouseWheel(int dx,int dy) noexcept;
    void keyState(const KeyStroke& key,bool down) noexcept;
    void releaseAllKeys() noexcept;
    void rotateRemoteInputPin() noexcept;
    std::optional<Rumble> takeRumble();
    Media& media() noexcept;
    // Ends the stream and the cloud session, then the worker. Blocks for up to about 8 seconds.
    void shutdown() noexcept;
private:
    struct Worker;
    std::unique_ptr<Worker> worker_;
};
}
