// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "classic_probe.hpp"
#include "stream/WebSocketClient.hpp"
#include "stream/media.hpp"
#include <memory>
namespace opennow {
// Owns the RTSP socket and media callbacks for one synchronous classic::run.
class NativeTransport {
public:
    NativeTransport(Media& media,StreamSettings settings,void* wakeHandle=nullptr,void (*consumeWake)(void*)=nullptr,void* wakeContext=nullptr)
        :media_(media),settings_(settings),wakeHandle_(wakeHandle),consumeWake_(consumeWake),wakeContext_(wakeContext){}
    ~NativeTransport();
    void attach(classic::Environment&);
    const StreamSettings& accepted() const {return settings_;}
    bool started() const {return started_;}
    void* wakeHandle() const noexcept {return wakeHandle_;}
    void consumeWake() const noexcept {if(consumeWake_)consumeWake_(wakeContext_);}
private:
    Media& media_;
    StreamSettings settings_;
    void* wakeHandle_=nullptr;
    void (*consumeWake_)(void*)=nullptr;
    void* wakeContext_=nullptr;
    std::unique_ptr<WebSocketClient> socket_;
    std::string inbox_;
    bool overflow_=false,started_=false;
    classic::Environment* env_=nullptr;
    static NativeTransport& self(void* p){return *static_cast<NativeTransport*>(p);}
};
}
