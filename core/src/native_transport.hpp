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
    NativeTransport(Media& media,StreamSettings settings):media_(media),settings_(settings){}
    ~NativeTransport();
    void attach(classic::Environment&);
    const StreamSettings& accepted() const {return settings_;}
    bool started() const {return started_;}
private:
    Media& media_;
    StreamSettings settings_;
    std::unique_ptr<WebSocketClient> socket_;
    std::string inbox_;
    bool overflow_=false,started_=false;
    classic::Environment* env_=nullptr;
    static NativeTransport& self(void* p){return *static_cast<NativeTransport*>(p);}
};
}
