// SPDX-License-Identifier: GPL-3.0-or-later
// Encrypted, authenticated, ultra-low-latency LAN UDP bridge for keyboard & mouse input.
#pragma once
#include "input_queue.hpp"
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace opennow::lan {

inline constexpr std::uint16_t defaultPort = 47999;
inline constexpr std::size_t maxEventsPerPacket = 16;
inline constexpr std::uint64_t idleTimeoutUs = 3000000; // 3 s without packets releases held keys

enum class EventKind : std::uint8_t {
    mouseMove = 1,
    mouseButton = 2,
    mouseWheel = 3,
    keyState = 4,
    releaseAll = 5,
    ping = 6,
};

struct LanEvent {
    EventKind kind = EventKind::mouseMove;
    std::uint8_t down = 0;
    std::uint8_t modifiers = 0;
    std::uint8_t button = 0;
    std::uint16_t a = 0; // dx (int16) or vk (uint16) or ping stamp low
    std::uint16_t b = 0; // dy (int16) or scan (uint16) or ping stamp high
};

struct Status {
    bool enabled = false;
    bool connected = false;
    std::string pin;
    std::string peerName;
    std::uint16_t port = 0;
    unsigned packets = 0;
    bool operator==(const Status&) const = default;
};

struct DiscoveredConsole {
    std::string host;
    std::uint16_t port = 0;
    std::string name;
    std::array<std::uint8_t, 16> serverSalt{};
    bool busy = false;
};

// Pure crypto/protocol helpers exposed for deterministic unit tests.
void deriveSessionKey(const char* pin4, const std::uint8_t serverSalt[16],
                      const std::uint8_t clientNonce[16], std::uint8_t outKey[32]) noexcept;
std::size_t sealInputPacket(const std::uint8_t key[32], std::uint32_t sessionToken, std::uint64_t seq,
                            const LanEvent* events, std::size_t count,
                            std::uint8_t* outBuf, std::size_t outCap) noexcept;
bool openInputPacket(const std::uint8_t key[32], std::uint32_t expectedToken,
                     const std::uint8_t* packet, std::size_t size,
                     std::uint64_t& seqOut, LanEvent* eventsOut, std::size_t& countOut) noexcept;

class ReplayWindow {
public:
    void reset() noexcept { highest_ = 0; mask_ = 0; }
    bool accept(std::uint64_t seq) noexcept;
private:
    std::uint64_t highest_ = 0;
    std::uint64_t mask_ = 0;
};

class Receiver {
public:
    using NotifyFn = void (*)(void*) noexcept;
    Receiver();
    ~Receiver();
    Receiver(const Receiver&) = delete;
    Receiver& operator=(const Receiver&) = delete;

    // Binds UDP socket on `port` (0 = ephemeral) and starts the high-priority receiver thread.
    bool start(std::uint16_t port, const char* consoleName, InputQueue& queue,
               NotifyFn onInput, void* inputCtx,
               NotifyFn onStatus = nullptr, void* statusCtx = nullptr);
    void stop() noexcept;
    // Controls whether incoming authenticated KBM events are pushed into `queue`.
    // Transitioning true -> false cancels held keys immediately.
    void setForwarding(bool on) noexcept;
    void rotatePin() noexcept;
    Status status() const;
    std::uint16_t boundPort() const noexcept { return boundPort_.load(std::memory_order_acquire); }
    bool running() const noexcept { return running_.load(std::memory_order_acquire); }

private:
    struct Wake;
    void loop();
    void initPinLocked() noexcept;
    void disconnectPeerLocked(bool notifyStatus) noexcept;

    mutable std::mutex lock_;
    Status status_{};
    std::string consoleName_{"Xbox"};
    std::array<std::uint8_t, 16> serverSalt_{};
    std::uint64_t consoleId_ = 0;
    unsigned failedHellos_ = 0;

    bool hasPeer_ = false;
    std::uint32_t sessionToken_ = 0;
    std::array<std::uint8_t, 32> sessionKey_{};
    ReplayWindow replay_{};
    std::uint64_t lastPacketUs_ = 0;

    InputQueue* queue_ = nullptr;
    NotifyFn onInput_ = nullptr;
    void* inputCtx_ = nullptr;
    NotifyFn onStatus_ = nullptr;
    void* statusCtx_ = nullptr;

    std::atomic_bool running_{false};
    std::atomic_bool stopRequested_{false};
    std::atomic_bool forwarding_{false};
    std::atomic<std::uint16_t> boundPort_{0};
    int socketFd_ = -1;
    std::thread thread_;
    std::unique_ptr<Wake> wake_;
};

class Sender {
public:
    Sender();
    ~Sender();
    Sender(const Sender&) = delete;
    Sender& operator=(const Sender&) = delete;

    // Sends a DISCOVER probe (broadcast if targetHost is null/empty, otherwise unicast).
    static bool discover(std::vector<DiscoveredConsole>& out, unsigned timeoutMs = 800,
                         std::uint16_t port = defaultPort, const char* targetHost = nullptr);

    // Authenticates with the console using its 4-digit PIN.
    bool connect(const std::string& host, std::uint16_t port, const std::string& pin,
                 const std::string& senderName, unsigned timeoutMs = 1500, std::string* errorOut = nullptr);
    void disconnect() noexcept;
    bool connected() const noexcept { return connected_; }

    bool sendEvents(const LanEvent* events, std::size_t count) noexcept;
    bool sendMouseMove(std::int16_t dx, std::int16_t dy) noexcept;
    bool sendMouseButton(std::uint8_t button, bool down) noexcept;
    bool sendMouseWheel(std::int16_t dx, std::int16_t dy) noexcept;
    bool sendKey(std::uint16_t vk, std::uint16_t scan, std::uint8_t modifiers, bool down) noexcept;
    bool sendReleaseAll() noexcept;
    // Sends an authenticated ping and waits up to timeoutMs for the signed PONG.
    bool ping(unsigned timeoutMs, double& rttMsOut) noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    bool connected_ = false;
    std::uint32_t sessionToken_ = 0;
    std::uint64_t seq_ = 0;
    std::array<std::uint8_t, 32> sessionKey_{};
};

} // namespace opennow::lan
