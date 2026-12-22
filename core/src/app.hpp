// SPDX-License-Identifier: GPL-3.0-or-later
// Sign-in, library, launch and stream lifecycle on one worker thread. Front ends draw snapshot()
// and post commands; they never touch the network.
#pragma once
#include "cloud.hpp"
#include "gfn.hpp"
#include "input/gamepad.hpp"
#include "input/rumble.hpp"
#include "stream/media.hpp"
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>
namespace opennow {
enum class Screen { starting, signIn, loading, library, launching, streaming, error };
struct LibraryItem { std::string title,store; bool operator==(const LibraryItem&) const=default; };
struct Snapshot {
    Screen screen=Screen::starting;
    std::string message;                 // one line for the user
    std::string code,url,qrUrl;          // signIn
    unsigned expiresIn=0;
    std::vector<LibraryItem> games;      // library
    unsigned page=0;bool hasNext=false;
    std::string title;                   // launching, streaming
    int queuePosition=-1;
    std::string stats;                   // streaming
    bool inputReady=false,signedIn=false;
};
class App {
public:
    App(VideoSink&,AudioSink&,const StreamSettings&);
    ~App();                              // same as shutdown()
    App(const App&)=delete;
    App& operator=(const App&)=delete;
    void start();
    Snapshot snapshot() const;
    void signIn();
    void signOut();
    void launch(unsigned index);
    void page(int direction);
    void back();                         // leave the queue, the stream or an error
    void input(const GamepadState&) noexcept;
    std::optional<Rumble> takeRumble();
    Media& media() noexcept;
    // Ends the stream and the cloud session, then the worker. Blocks for up to about 8 seconds.
    void shutdown() noexcept;
private:
    struct Worker;
    std::unique_ptr<Worker> worker_;
};
}
