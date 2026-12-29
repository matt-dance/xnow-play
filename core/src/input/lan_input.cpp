// SPDX-License-Identifier: GPL-3.0-or-later
#include "lan_input.hpp"
#include "../platform.h"
#include "../random.hpp"
#include <mbedtls/chachapoly.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/sha256.h>
extern "C" {
#include "socket.h"
#include "socket_compat.h"
}
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif
#include <algorithm>
#include <cstdio>
#include <cstring>

namespace opennow::lan {
namespace {

constexpr std::uint8_t kMagic[4] = {'X', 'K', 'B', 1};
constexpr std::uint8_t kTypeDiscover = 0x01;
constexpr std::uint8_t kTypeAnnounce = 0x02;
constexpr std::uint8_t kTypeHello = 0x03;
constexpr std::uint8_t kTypeHelloOk = 0x04;
constexpr std::uint8_t kTypeHelloErr = 0x05;
constexpr std::uint8_t kTypeInput = 0x10;
constexpr std::uint8_t kTypePong = 0x11;
constexpr std::uint8_t kTypeBye = 0x12;

constexpr std::size_t kDiscoverSize = 16;
constexpr std::size_t kAnnounceSize = 72;
constexpr std::size_t kHelloSize = 88;
constexpr std::size_t kHelloOkSize = 60;
constexpr std::size_t kHelloErrSize = 24;
constexpr std::size_t kHeaderSize = 20;
constexpr std::size_t kEventSize = 8;
constexpr std::size_t kTagSize = 16;
constexpr std::size_t kPongSize = kHeaderSize + 4 + kTagSize; // 40 bytes
constexpr std::size_t kByeSize = kHeaderSize + kTagSize;      // 36 bytes
constexpr unsigned kMaxFailedHellos = 5;

inline void putLe16(std::uint8_t* p, std::uint16_t v) noexcept {
    p[0] = static_cast<std::uint8_t>(v);
    p[1] = static_cast<std::uint8_t>(v >> 8);
}
inline void putLe32(std::uint8_t* p, std::uint32_t v) noexcept {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<std::uint8_t>(v >> (8 * i));
}
inline void putLe64(std::uint8_t* p, std::uint64_t v) noexcept {
    for (int i = 0; i < 8; ++i) p[i] = static_cast<std::uint8_t>(v >> (8 * i));
}
inline std::uint16_t getLe16(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>(p[0] | (static_cast<std::uint16_t>(p[1]) << 8));
}
inline std::uint32_t getLe32(const std::uint8_t* p) noexcept {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}
inline std::uint64_t getLe64(const std::uint8_t* p) noexcept {
    std::uint64_t v = 0;
    for (int i = 7; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}

bool validMagic(const std::uint8_t* p, std::size_t n) noexcept {
    return n >= 5 && std::memcmp(p, kMagic, 4) == 0;
}

bool ctEqual(const std::uint8_t* a, const std::uint8_t* b, std::size_t n) noexcept {
    volatile std::uint8_t diff = 0;
    for (std::size_t i = 0; i < n; ++i) diff |= static_cast<std::uint8_t>(a[i] ^ b[i]);
    return diff == 0;
}

inline void secureErase(void* p, std::size_t n) noexcept {
    if (p && n) mbedtls_platform_zeroize(p, n);
}

void hmacSha256(const std::uint8_t key[32], const std::uint8_t* msg, std::size_t len,
                std::uint8_t out[32]) noexcept {
    std::uint8_t ipad[64], opad[64];
    std::memset(ipad, 0x36, sizeof(ipad));
    std::memset(opad, 0x5c, sizeof(opad));
    for (std::size_t i = 0; i < 32; ++i) {
        ipad[i] ^= key[i];
        opad[i] ^= key[i];
    }
    std::uint8_t inner[32];
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts(&ctx, 0);
    mbedtls_sha256_update(&ctx, ipad, sizeof(ipad));
    if (len) mbedtls_sha256_update(&ctx, msg, len);
    mbedtls_sha256_finish(&ctx, inner);
    mbedtls_sha256_starts(&ctx, 0);
    mbedtls_sha256_update(&ctx, opad, sizeof(opad));
    mbedtls_sha256_update(&ctx, inner, sizeof(inner));
    mbedtls_sha256_finish(&ctx, out);
    mbedtls_sha256_free(&ctx);
    secureErase(ipad, sizeof(ipad));
    secureErase(opad, sizeof(opad));
    secureErase(inner, sizeof(inner));
}

void makeNonce(std::uint32_t sessionToken, std::uint64_t seq, bool fromServer, std::uint8_t nonce[12]) noexcept {
    const std::uint32_t dirToken = fromServer ? (sessionToken | 0x80000000u) : (sessionToken & 0x7fffffffu);
    putLe32(nonce, dirToken);
    putLe64(nonce + 4, seq);
}

void computeHelloTag(const std::uint8_t key[32], const std::uint8_t clientNonce[16],
                     const std::uint8_t serverSalt[16], const std::uint8_t senderName[32],
                     std::uint8_t out[32]) noexcept {
    std::uint8_t msg[6 + 16 + 16 + 32];
    std::memcpy(msg, "HELLO|", 6);
    std::memcpy(msg + 6, clientNonce, 16);
    std::memcpy(msg + 22, serverSalt, 16);
    std::memcpy(msg + 38, senderName, 32);
    hmacSha256(key, msg, sizeof(msg), out);
}

void computeHelloOkTag(const std::uint8_t key[32], std::uint32_t sessionToken,
                       const std::uint8_t clientNonce[16], std::uint8_t out[32]) noexcept {
    std::uint8_t msg[9 + 4 + 16];
    std::memcpy(msg, "HELLO_OK|", 9);
    putLe32(msg + 9, sessionToken);
    std::memcpy(msg + 13, clientNonce, 16);
    hmacSha256(key, msg, sizeof(msg), out);
}

std::string sanitizeName(const std::uint8_t* raw, std::size_t maxLen, const char* fallback) {
    std::string out;
    out.reserve(maxLen);
    for (std::size_t i = 0; i < maxLen && raw[i]; ++i) {
        const unsigned char c = raw[i];
        if (c >= 32 && c < 127) out.push_back(static_cast<char>(c));
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    const auto first = out.find_first_not_of(' ');
    if (first == std::string::npos) return fallback;
    return out.substr(first);
}

bool validPin(const std::string& pin) noexcept {
    if (pin.size() != 4) return false;
    for (char c : pin) if (c < '0' || c > '9') return false;
    return true;
}

std::string generatePin() {
    // Unbiased 4-digit PIN (0000..9999) via rejection sampling on uint16.
    for (int tries = 0; tries < 64; ++tries) {
        std::uint8_t r[2]{};
        if (!randomBytes(r, sizeof(r))) break;
        const unsigned v = static_cast<unsigned>(r[0]) | (static_cast<unsigned>(r[1]) << 8);
        if (v < 60000u) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "%04u", v % 10000u);
            return buf;
        }
    }
    return "0000";
}

void enableBroadcast(int fd) noexcept {
    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_BROADCAST, SOCKOPT(&yes), sizeof(yes));
}

bool sealFrame(const std::uint8_t key[32], std::uint8_t type, std::uint8_t count,
               std::uint32_t sessionToken, std::uint64_t seq, bool fromServer,
               const std::uint8_t* plain, std::size_t plainLen,
               std::uint8_t* outBuf, std::size_t outCap) noexcept {
    const std::size_t total = kHeaderSize + plainLen + kTagSize;
    if (outCap < total) return false;
    std::memcpy(outBuf, kMagic, 4);
    outBuf[4] = type;
    outBuf[5] = count;
    outBuf[6] = 0;
    outBuf[7] = 0;
    putLe32(outBuf + 8, sessionToken & 0x7fffffffu);
    putLe64(outBuf + 12, seq);
    std::uint8_t nonce[12];
    makeNonce(sessionToken, seq, fromServer, nonce);
    mbedtls_chachapoly_context ctx;
    mbedtls_chachapoly_init(&ctx);
    const int ok = mbedtls_chachapoly_setkey(&ctx, key) == 0 &&
                   mbedtls_chachapoly_encrypt_and_tag(&ctx, plainLen, nonce,
                                                      outBuf, kHeaderSize,
                                                      plain, outBuf + kHeaderSize,
                                                      outBuf + kHeaderSize + plainLen) == 0;
    mbedtls_chachapoly_free(&ctx);
    return ok != 0;
}

bool openFrame(const std::uint8_t key[32], std::uint8_t expectedType,
               std::uint32_t expectedToken, bool fromServer,
               const std::uint8_t* packet, std::size_t size,
               std::uint8_t& countOut, std::uint64_t& seqOut,
               std::uint8_t* plainOut, std::size_t plainCap, std::size_t& plainLenOut) noexcept {
    if (!packet || size < kHeaderSize + kTagSize || !validMagic(packet, size)) return false;
    if (packet[4] != expectedType) return false;
    const std::uint32_t token = getLe32(packet + 8);
    if (token != (expectedToken & 0x7fffffffu)) return false;
    const std::size_t plainLen = size - kHeaderSize - kTagSize;
    if (plainLen > plainCap) return false;
    const std::uint64_t seq = getLe64(packet + 12);
    if (seq == 0) return false;
    std::uint8_t nonce[12];
    makeNonce(token, seq, fromServer, nonce);
    mbedtls_chachapoly_context ctx;
    mbedtls_chachapoly_init(&ctx);
    const int ok = mbedtls_chachapoly_setkey(&ctx, key) == 0 &&
                   mbedtls_chachapoly_auth_decrypt(&ctx, plainLen, nonce,
                                                   packet, kHeaderSize,
                                                   packet + kHeaderSize + plainLen,
                                                   packet + kHeaderSize, plainOut) == 0;
    mbedtls_chachapoly_free(&ctx);
    if (!ok) return false;
    countOut = packet[5];
    seqOut = seq;
    plainLenOut = plainLen;
    return true;
}

} // namespace

void deriveSessionKey(const char* pin4, const std::uint8_t serverSalt[16],
                      const std::uint8_t clientNonce[16], std::uint8_t outKey[32]) noexcept {
    std::uint8_t h[32]{};
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts(&ctx, 0);
    mbedtls_sha256_update(&ctx, reinterpret_cast<const std::uint8_t*>("XNOW-KBM-v1|"), 12);
    mbedtls_sha256_update(&ctx, serverSalt, 16);
    mbedtls_sha256_update(&ctx, reinterpret_cast<const std::uint8_t*>("|"), 1);
    const std::size_t pinLen = pin4 ? std::strlen(pin4) : 0;
    if (pinLen) mbedtls_sha256_update(&ctx, reinterpret_cast<const std::uint8_t*>(pin4), pinLen);
    mbedtls_sha256_finish(&ctx, h);
    for (unsigned round = 0; round < 4095; ++round) {
        mbedtls_sha256_starts(&ctx, 0);
        mbedtls_sha256_update(&ctx, h, 32);
        mbedtls_sha256_update(&ctx, serverSalt, 16);
        mbedtls_sha256_finish(&ctx, h);
    }
    mbedtls_sha256_starts(&ctx, 0);
    mbedtls_sha256_update(&ctx, reinterpret_cast<const std::uint8_t*>("XNOW-KBM-KEY|"), 13);
    mbedtls_sha256_update(&ctx, h, 32);
    mbedtls_sha256_update(&ctx, clientNonce, 16);
    mbedtls_sha256_update(&ctx, serverSalt, 16);
    mbedtls_sha256_finish(&ctx, outKey);
    mbedtls_sha256_free(&ctx);
    secureErase(h, sizeof(h));
}

std::size_t sealInputPacket(const std::uint8_t key[32], std::uint32_t sessionToken, std::uint64_t seq,
                            const LanEvent* events, std::size_t count,
                            std::uint8_t* outBuf, std::size_t outCap) noexcept {
    if (!events || count == 0 || count > maxEventsPerPacket || seq == 0) return 0;
    std::uint8_t plain[maxEventsPerPacket * kEventSize];
    for (std::size_t i = 0; i < count; ++i) {
        std::uint8_t* p = plain + i * kEventSize;
        p[0] = static_cast<std::uint8_t>(events[i].kind);
        p[1] = events[i].down;
        p[2] = events[i].modifiers;
        p[3] = events[i].button;
        putLe16(p + 4, events[i].a);
        putLe16(p + 6, events[i].b);
    }
    const std::size_t plainLen = count * kEventSize;
    if (!sealFrame(key, kTypeInput, static_cast<std::uint8_t>(count), sessionToken, seq, false,
                   plain, plainLen, outBuf, outCap)) {
        return 0;
    }
    return kHeaderSize + plainLen + kTagSize;
}

bool openInputPacket(const std::uint8_t key[32], std::uint32_t expectedToken,
                     const std::uint8_t* packet, std::size_t size,
                     std::uint64_t& seqOut, LanEvent* eventsOut, std::size_t& countOut) noexcept {
    std::uint8_t plain[maxEventsPerPacket * kEventSize];
    std::uint8_t count = 0;
    std::size_t plainLen = 0;
    if (!openFrame(key, kTypeInput, expectedToken, false, packet, size, count, seqOut,
                   plain, sizeof(plain), plainLen)) {
        return false;
    }
    if (count == 0 || count > maxEventsPerPacket || plainLen != static_cast<std::size_t>(count) * kEventSize) {
        return false;
    }
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint8_t* p = plain + i * kEventSize;
        eventsOut[i].kind = static_cast<EventKind>(p[0]);
        eventsOut[i].down = p[1];
        eventsOut[i].modifiers = p[2];
        eventsOut[i].button = p[3];
        eventsOut[i].a = getLe16(p + 4);
        eventsOut[i].b = getLe16(p + 6);
    }
    countOut = count;
    return true;
}

bool ReplayWindow::accept(std::uint64_t seq) noexcept {
    if (seq == 0) return false;
    if (highest_ == 0) {
        highest_ = seq;
        mask_ = 1ULL;
        return true;
    }
    if (seq > highest_) {
        const std::uint64_t shift = seq - highest_;
        mask_ = shift >= 64 ? 1ULL : ((mask_ << shift) | 1ULL);
        highest_ = seq;
        return true;
    }
    const std::uint64_t diff = highest_ - seq;
    if (diff >= 64) return false;
    const std::uint64_t bit = 1ULL << diff;
    if (mask_ & bit) return false;
    mask_ |= bit;
    return true;
}

struct Receiver::Wake {
    Wake() noexcept {
#ifdef _WIN32
        event = CreateEventExW(nullptr, nullptr, 0, EVENT_MODIFY_STATE | SYNCHRONIZE);
#else
        if (pipe(fds) == 0) {
            for (int fd : fds) {
                const int flags = fcntl(fd, F_GETFL, 0);
                if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
                const int clo = fcntl(fd, F_GETFD, 0);
                if (clo >= 0) fcntl(fd, F_SETFD, clo | FD_CLOEXEC);
            }
        }
#endif
    }
    ~Wake() noexcept {
#ifdef _WIN32
        if (event) CloseHandle(event);
#else
        for (int fd : fds) if (fd >= 0) close(fd);
#endif
    }
    void signal() noexcept {
#ifdef _WIN32
        if (event) SetEvent(event);
#else
        if (fds[1] >= 0) { const char b = 1; if (write(fds[1], &b, 1) < 0) {} }
#endif
    }
    void consume() noexcept {
#ifdef _WIN32
        if (event) ResetEvent(event);
#else
        if (fds[0] >= 0) { char buf[64]; while (read(fds[0], buf, sizeof(buf)) > 0) {} }
#endif
    }
    void* handle() noexcept {
#ifdef _WIN32
        return event;
#else
        return fds[0] >= 0 ? &fds[0] : nullptr;
#endif
    }
#ifdef _WIN32
    HANDLE event = nullptr;
#else
    int fds[2] = {-1, -1};
#endif
};

Receiver::Receiver() = default;
Receiver::~Receiver() { stop(); }

void Receiver::initPinLocked() noexcept {
    status_.pin = generatePin();
    randomBytes(serverSalt_.data(), serverSalt_.size());
    std::uint8_t idBytes[8]{};
    randomBytes(idBytes, sizeof(idBytes));
    consoleId_ = getLe64(idBytes);
    failedHellos_ = 0;
}

void Receiver::disconnectPeerLocked(bool notifyStatus) noexcept {
    if (!hasPeer_) return;
    hasPeer_ = false;
    sessionToken_ = 0;
    secureErase(sessionKey_.data(), sessionKey_.size());
    replay_.reset();
    lastPacketUs_ = 0;
    status_.connected = false;
    status_.peerName.clear();
    if (queue_) queue_->cancel();
    if (onInput_) onInput_(inputCtx_);
    opennow_media_note("KBM sender disconnected");
    if (notifyStatus && onStatus_) {
        auto fn = onStatus_;
        auto ctx = statusCtx_;
        lock_.unlock();
        fn(ctx);
        lock_.lock();
    }
}

bool Receiver::start(std::uint16_t port, const char* consoleName, InputQueue& queue,
                     NotifyFn onInput, void* inputCtx,
                     NotifyFn onStatus, void* statusCtx) {
    stop();
    UdpSocket sock{};
    if (udp_socket_open(&sock, AF_INET, static_cast<int>(port)) < 0) {
        opennow_media_note("KBM receiver failed to bind UDP socket");
        return false;
    }
    enableBroadcast(sock.fd);
    {
        std::lock_guard g(lock_);
        consoleName_ = consoleName && *consoleName ? consoleName : "Xbox";
        queue_ = &queue;
        onInput_ = onInput;
        inputCtx_ = inputCtx;
        onStatus_ = onStatus;
        statusCtx_ = statusCtx;
        socketFd_ = sock.fd;
        status_ = {};
        status_.enabled = true;
        status_.port = sock.bind_addr.port;
        initPinLocked();
        hasPeer_ = false;
        sessionToken_ = 0;
        secureErase(sessionKey_.data(), sessionKey_.size());
        replay_.reset();
        lastPacketUs_ = 0;
    }
    wake_ = std::make_unique<Wake>();
    stopRequested_.store(false, std::memory_order_release);
    boundPort_.store(sock.bind_addr.port, std::memory_order_release);
    running_.store(true, std::memory_order_release);
    thread_ = std::thread([this] { loop(); });
    opennow_media_note("KBM receiver enabled");
    if (onStatus) onStatus(statusCtx);
    return true;
}

void Receiver::stop() noexcept {
    stopRequested_.store(true, std::memory_order_release);
    if (wake_) wake_->signal();
    if (thread_.joinable()) thread_.join();
    NotifyFn notify = nullptr;
    void* notifyCtx = nullptr;
    bool wasEnabled = false;
    {
        std::lock_guard g(lock_);
        wasEnabled = status_.enabled;
        if (hasPeer_) {
            hasPeer_ = false;
            sessionToken_ = 0;
            secureErase(sessionKey_.data(), sessionKey_.size());
            replay_.reset();
            if (queue_) queue_->cancel();
            if (onInput_) onInput_(inputCtx_);
        }
        if (socketFd_ >= 0) {
            UdpSocket s{};
            s.fd = socketFd_;
            udp_socket_close(&s);
            socketFd_ = -1;
        }
        secureErase(serverSalt_.data(), serverSalt_.size());
        if (!status_.pin.empty()) {
            secureErase(status_.pin.data(), status_.pin.size());
        }
        status_ = {};
        notify = onStatus_;
        notifyCtx = statusCtx_;
    }
    wake_.reset();
    boundPort_.store(0, std::memory_order_release);
    running_.store(false, std::memory_order_release);
    if (wasEnabled) {
        opennow_media_note("KBM receiver disabled");
        if (notify) notify(notifyCtx);
    }
}

void Receiver::setForwarding(bool on) noexcept {
    const bool prev = forwarding_.exchange(on, std::memory_order_acq_rel);
    if (prev && !on) {
        std::lock_guard g(lock_);
        if (queue_) queue_->cancel();
        if (onInput_) onInput_(inputCtx_);
    }
}

void Receiver::rotatePin() noexcept {
    NotifyFn notify = nullptr;
    void* notifyCtx = nullptr;
    {
        std::lock_guard g(lock_);
        if (!status_.enabled) return;
        disconnectPeerLocked(false);
        initPinLocked();
        notify = onStatus_;
        notifyCtx = statusCtx_;
    }
    if (notify) notify(notifyCtx);
}

Status Receiver::status() const {
    std::lock_guard g(lock_);
    return status_;
}

void Receiver::loop() {
    opennow_raise_thread_priority(2);
    UdpSocket sock{};
    {
        std::lock_guard g(lock_);
        sock.fd = socketFd_;
        sock.bind_addr.family = AF_INET;
        sock.bind_addr.port = status_.port;
    }
    std::uint8_t buf[256];
    LanEvent events[maxEventsPerPacket];
    while (!stopRequested_.load(std::memory_order_acquire)) {
        const int ready = udp_socket_wait_wake(&sock, 250, wake_ ? wake_->handle() : nullptr);
        if (stopRequested_.load(std::memory_order_acquire)) break;
        if (ready == 2 && wake_) {
            wake_->consume();
            continue;
        }
        const auto now = opennow_clock_us();
        if (ready == 1) {
            for (unsigned burst = 0; burst < 64 && !stopRequested_.load(std::memory_order_acquire); ++burst) {
                if (burst > 0 && udp_socket_wait(&sock, 0) <= 0) break;
                Address from{};
                const int n = udp_socket_recvfrom(&sock, &from, buf, static_cast<int>(sizeof(buf)));
                if (n <= 0) break;
                const auto size = static_cast<std::size_t>(n);
                if (!validMagic(buf, size)) continue;
                const std::uint8_t type = buf[4];

                if (type == kTypeDiscover && size >= kDiscoverSize) {
                    std::uint8_t reply[kAnnounceSize]{};
                    std::memcpy(reply, kMagic, 4);
                    reply[4] = kTypeAnnounce;
                    {
                        std::lock_guard g(lock_);
                        reply[5] = hasPeer_ ? 1u : 0u;
                        putLe16(reply + 6, status_.port);
                        std::memcpy(reply + 8, buf + 8, 8); // echo probeNonce
                        putLe64(reply + 16, consoleId_);
                        std::memcpy(reply + 24, serverSalt_.data(), 16);
                        const std::size_t copyLen = std::min<std::size_t>(consoleName_.size(), 31);
                        std::memcpy(reply + 40, consoleName_.data(), copyLen);
                    }
                    udp_socket_sendto(&sock, &from, reply, static_cast<int>(sizeof(reply)));
                } else if (type == kTypeHello && size >= kHelloSize) {
                    const std::uint8_t* clientNonce = buf + 8;
                    const std::uint8_t* clientTag = buf + 24;
                    const std::uint8_t* rawName = buf + 56;
                    std::uint8_t candidateKey[32]{};
                    std::uint8_t expectedTag[32]{};
                    std::uint8_t saltCopy[16]{};
                    std::string pinCopy;
                    {
                        std::lock_guard g(lock_);
                        std::memcpy(saltCopy, serverSalt_.data(), 16);
                        pinCopy = status_.pin;
                    }
                    deriveSessionKey(pinCopy.c_str(), saltCopy, clientNonce, candidateKey);
                    secureErase(pinCopy.data(), pinCopy.size());
                    computeHelloTag(candidateKey, clientNonce, saltCopy, rawName, expectedTag);

                    if (!ctEqual(clientTag, expectedTag, 32)) {
                        secureErase(candidateKey, sizeof(candidateKey));
                        bool rotated = false;
                        NotifyFn notify = nullptr;
                        void* notifyCtx = nullptr;
                        {
                            std::lock_guard g(lock_);
                            if (++failedHellos_ >= kMaxFailedHellos) {
                                initPinLocked();
                                rotated = true;
                                notify = onStatus_;
                                notifyCtx = statusCtx_;
                            }
                        }
                        std::uint8_t err[kHelloErrSize]{};
                        std::memcpy(err, kMagic, 4);
                        err[4] = kTypeHelloErr;
                        err[5] = rotated ? 2u : 1u; // 1 = bad pin, 2 = rotated pin
                        std::memcpy(err + 8, clientNonce, 16);
                        udp_socket_sendto(&sock, &from, err, static_cast<int>(sizeof(err)));
                        if (rotated) {
                            opennow_media_note("KBM PIN rotated after failed attempts");
                            if (notify) notify(notifyCtx);
                        }
                        continue;
                    }

                    std::uint8_t tokenBytes[4]{};
                    randomBytes(tokenBytes, sizeof(tokenBytes));
                    std::uint32_t token = getLe32(tokenBytes) & 0x7fffffffu;
                    if (token == 0) token = 1;
                    std::uint8_t serverTag[32]{};
                    computeHelloOkTag(candidateKey, token, clientNonce, serverTag);

                    std::uint8_t okReply[kHelloOkSize]{};
                    std::memcpy(okReply, kMagic, 4);
                    okReply[4] = kTypeHelloOk;
                    putLe32(okReply + 8, token);
                    std::memcpy(okReply + 12, clientNonce, 16);
                    std::memcpy(okReply + 28, serverTag, 32);

                    NotifyFn notify = nullptr;
                    void* notifyCtx = nullptr;
                    {
                        std::lock_guard g(lock_);
                        if (hasPeer_ && queue_) queue_->cancel();
                        hasPeer_ = true;
                        failedHellos_ = 0;
                        sessionToken_ = token;
                        std::memcpy(sessionKey_.data(), candidateKey, 32);
                        replay_.reset();
                        lastPacketUs_ = opennow_clock_us();
                        status_.connected = true;
                        status_.peerName = sanitizeName(rawName, 32, "Computer");
                        notify = onStatus_;
                        notifyCtx = statusCtx_;
                    }
                    secureErase(candidateKey, sizeof(candidateKey));
                    udp_socket_sendto(&sock, &from, okReply, static_cast<int>(sizeof(okReply)));
                    opennow_media_note("KBM sender connected");
                    if (notify) notify(notifyCtx);
                } else if (type == kTypeInput) {
                    std::array<std::uint8_t, 32> key{};
                    std::uint32_t token = 0;
                    {
                        std::lock_guard g(lock_);
                        if (!hasPeer_) continue;
                        key = sessionKey_;
                        token = sessionToken_;
                    }
                    std::uint64_t seq = 0;
                    std::size_t count = 0;
                    if (!openInputPacket(key.data(), token, buf, size, seq, events, count)) {
                        secureErase(key.data(), key.size());
                        continue;
                    }
                    bool accepted = false;
                    {
                        std::lock_guard g(lock_);
                        if (hasPeer_ && sessionToken_ == token && replay_.accept(seq)) {
                            accepted = true;
                            lastPacketUs_ = opennow_clock_us();
                            ++status_.packets;
                        }
                    }
                    if (!accepted) {
                        secureErase(key.data(), key.size());
                        continue;
                    }
                    const bool forward = forwarding_.load(std::memory_order_acquire);
                    bool pushed = false;
                    for (std::size_t i = 0; i < count; ++i) {
                        const auto& ev = events[i];
                        if (ev.kind == EventKind::ping) {
                            std::uint8_t echo[4];
                            putLe16(echo, ev.a);
                            putLe16(echo + 2, ev.b);
                            std::uint8_t pong[kPongSize];
                            if (sealFrame(key.data(), kTypePong, 1, token, seq, true, echo, sizeof(echo), pong, sizeof(pong))) {
                                udp_socket_sendto(&sock, &from, pong, static_cast<int>(sizeof(pong)));
                            }
                            continue;
                        }
                        if (ev.kind == EventKind::releaseAll) {
                            if (queue_) { queue_->cancel(); pushed = true; }
                            continue;
                        }
                        if (!forward || !queue_) continue;
                        switch (ev.kind) {
                        case EventKind::mouseMove: {
                            const auto dx = static_cast<std::int16_t>(ev.a);
                            const auto dy = static_cast<std::int16_t>(ev.b);
                            if (dx || dy) { queue_->move(dx, dy); pushed = true; }
                            break;
                        }
                        case EventKind::mouseButton:
                            if (ev.button >= 1 && ev.button <= 5) {
                                queue_->button(ev.button, ev.down != 0);
                                pushed = true;
                            }
                            break;
                        case EventKind::mouseWheel: {
                            const auto dx = static_cast<std::int16_t>(ev.a);
                            const auto dy = static_cast<std::int16_t>(ev.b);
                            if (dx || dy) { queue_->wheel(dx, dy); pushed = true; }
                            break;
                        }
                        case EventKind::keyState:
                            if (ev.a || ev.b) {
                                KeyStroke ks{ev.a, ev.b, static_cast<std::uint8_t>(ev.modifiers & 7u)};
                                queue_->keyState(ks, ev.down != 0);
                                pushed = true;
                            }
                            break;
                        default:
                            break;
                        }
                    }
                    secureErase(key.data(), key.size());
                    if (pushed && onInput_) onInput_(inputCtx_);
                } else if (type == kTypeBye && size == kByeSize) {
                    std::array<std::uint8_t, 32> key{};
                    std::uint32_t token = 0;
                    {
                        std::lock_guard g(lock_);
                        if (!hasPeer_) continue;
                        key = sessionKey_;
                        token = sessionToken_;
                    }
                    std::uint8_t cnt = 0;
                    std::uint64_t seq = 0;
                    std::size_t plainLen = 0;
                    std::uint8_t dummy[1];
                    const bool ok = openFrame(key.data(), kTypeBye, token, false, buf, size, cnt, seq, dummy, 0, plainLen);
                    secureErase(key.data(), key.size());
                    if (ok) {
                        std::lock_guard g(lock_);
                        if (hasPeer_ && sessionToken_ == token && replay_.accept(seq)) {
                            disconnectPeerLocked(true);
                        }
                    }
                }
            }
        }
        // Release held inputs cleanly if the sender disappears without sending BYE.
        std::lock_guard g(lock_);
        if (hasPeer_ && now >= lastPacketUs_ + idleTimeoutUs) {
            disconnectPeerLocked(true);
        }
    }
}

struct Sender::Impl {
    UdpSocket sock{};
    Address target{};
    bool open = false;
    ~Impl() {
        if (open) {
            udp_socket_close(&sock);
            open = false;
        }
    }
};

Sender::Sender() = default;
Sender::~Sender() { disconnect(); }

bool Sender::discover(std::vector<DiscoveredConsole>& out, unsigned timeoutMs,
                      std::uint16_t port, const char* targetHost) {
    out.clear();
    UdpSocket sock{};
    if (udp_socket_open(&sock, AF_INET, 0) < 0) return false;
    enableBroadcast(sock.fd);

    Address dest{};
    addr_set_family(&dest, AF_INET);
    const char* addrStr = (targetHost && *targetHost) ? targetHost : "255.255.255.255";
    if (!addr_from_string(addrStr, &dest)) {
        udp_socket_close(&sock);
        return false;
    }
    addr_set_port(&dest, port);

    std::uint8_t probe[kDiscoverSize]{};
    std::memcpy(probe, kMagic, 4);
    probe[4] = kTypeDiscover;
    randomBytes(probe + 8, 8);

    const std::uint64_t deadline = opennow_clock_us() + static_cast<std::uint64_t>(timeoutMs) * 1000ull;
    std::uint64_t nextSend = 0;
    std::uint8_t buf[256];

    while (true) {
        const auto now = opennow_clock_us();
        if (now >= nextSend) {
            udp_socket_sendto(&sock, &dest, probe, static_cast<int>(sizeof(probe)));
            nextSend = now + 200000;
        }
        if (now >= deadline) break;
        const int waitMs = static_cast<int>(std::min<std::uint64_t>(50, (deadline - now + 999) / 1000));
        if (udp_socket_wait(&sock, waitMs) <= 0) continue;
        Address from{};
        const int n = udp_socket_recvfrom(&sock, &from, buf, static_cast<int>(sizeof(buf)));
        if (n < static_cast<int>(kAnnounceSize)) continue;
        if (!validMagic(buf, static_cast<std::size_t>(n)) || buf[4] != kTypeAnnounce) continue;
        if (std::memcmp(buf + 8, probe + 8, 8) != 0) continue;

        char ipBuf[ADDRSTRLEN]{};
        if (!addr_to_string(&from, ipBuf, sizeof(ipBuf))) continue;
        const std::uint16_t inputPort = getLe16(buf + 6);
        const bool duplicate = std::any_of(out.begin(), out.end(), [&](const DiscoveredConsole& d) {
            return d.host == ipBuf && d.port == inputPort;
        });
        if (duplicate) continue;

        DiscoveredConsole found;
        found.host = ipBuf;
        found.port = inputPort;
        found.busy = (buf[5] & 1u) != 0;
        std::memcpy(found.serverSalt.data(), buf + 24, 16);
        found.name = sanitizeName(buf + 40, 32, "Xbox");
        out.push_back(std::move(found));
        if (targetHost && *targetHost) break; // direct host lookup found
    }

    udp_socket_close(&sock);
    return !out.empty();
}

bool Sender::connect(const std::string& host, std::uint16_t port, const std::string& pin,
                     const std::string& senderName, unsigned timeoutMs, std::string* errorOut) {
    disconnect();
    if (!validPin(pin)) {
        if (errorOut) *errorOut = "PIN must be 4 digits";
        return false;
    }
    std::vector<DiscoveredConsole> found;
    if (!discover(found, std::min(timeoutMs, 1000u), port, host.c_str()) || found.empty()) {
        if (errorOut) *errorOut = "Console did not respond on the local network";
        return false;
    }
    const auto& target = found.front();
    auto impl = std::make_unique<Impl>();
    if (udp_socket_open(&impl->sock, AF_INET, 0) < 0) {
        if (errorOut) *errorOut = "Could not open UDP socket";
        return false;
    }
    impl->open = true;
    addr_set_family(&impl->target, AF_INET);
    if (!addr_from_string(target.host.c_str(), &impl->target)) {
        if (errorOut) *errorOut = "Invalid console address";
        return false;
    }
    addr_set_port(&impl->target, target.port);

    std::uint8_t clientNonce[16]{};
    randomBytes(clientNonce, sizeof(clientNonce));
    std::uint8_t key[32]{};
    deriveSessionKey(pin.c_str(), target.serverSalt.data(), clientNonce, key);

    std::uint8_t nameField[32]{};
    const std::string cleanName = senderName.empty() ? "Computer" : senderName;
    std::memcpy(nameField, cleanName.data(), std::min<std::size_t>(cleanName.size(), 31));

    std::uint8_t tag[32]{};
    computeHelloTag(key, clientNonce, target.serverSalt.data(), nameField, tag);

    std::uint8_t hello[kHelloSize]{};
    std::memcpy(hello, kMagic, 4);
    hello[4] = kTypeHello;
    std::memcpy(hello + 8, clientNonce, 16);
    std::memcpy(hello + 24, tag, 32);
    std::memcpy(hello + 56, nameField, 32);

    const std::uint64_t deadline = opennow_clock_us() + static_cast<std::uint64_t>(timeoutMs) * 1000ull;
    std::uint64_t nextSend = 0;
    std::uint8_t buf[256];
    while (true) {
        const auto now = opennow_clock_us();
        if (now >= nextSend) {
            udp_socket_sendto(&impl->sock, &impl->target, hello, static_cast<int>(sizeof(hello)));
            nextSend = now + 250000;
        }
        if (now >= deadline) break;
        const int waitMs = static_cast<int>(std::min<std::uint64_t>(50, (deadline - now + 999) / 1000));
        if (udp_socket_wait(&impl->sock, waitMs) <= 0) continue;
        Address from{};
        const int n = udp_socket_recvfrom(&impl->sock, &from, buf, static_cast<int>(sizeof(buf)));
        if (n <= 0 || !validMagic(buf, static_cast<std::size_t>(n))) continue;

        if (buf[4] == kTypeHelloErr && static_cast<std::size_t>(n) >= kHelloErrSize &&
            std::memcmp(buf + 8, clientNonce, 16) == 0) {
            secureErase(key, sizeof(key));
            if (errorOut) {
                *errorOut = buf[5] == 2u ? "Wrong PIN — Xbox generated a new PIN" : "Wrong 4-digit PIN";
            }
            return false;
        }
        if (buf[4] == kTypeHelloOk && static_cast<std::size_t>(n) >= kHelloOkSize &&
            std::memcmp(buf + 12, clientNonce, 16) == 0) {
            const std::uint32_t token = getLe32(buf + 8);
            std::uint8_t expectedServerTag[32]{};
            computeHelloOkTag(key, token, clientNonce, expectedServerTag);
            if (!ctEqual(buf + 28, expectedServerTag, 32)) {
                secureErase(key, sizeof(key));
                if (errorOut) *errorOut = "Console authentication failed";
                return false;
            }
            impl_ = std::move(impl);
            std::memcpy(sessionKey_.data(), key, 32);
            secureErase(key, sizeof(key));
            sessionToken_ = token;
            seq_ = 0;
            connected_ = true;
            return true;
        }
    }
    secureErase(key, sizeof(key));
    if (errorOut) *errorOut = "Timed out waiting for Xbox pairing reply";
    return false;
}

void Sender::disconnect() noexcept {
    if (connected_ && impl_ && impl_->open) {
        sendReleaseAll();
        std::uint8_t bye[kByeSize];
        if (sealFrame(sessionKey_.data(), kTypeBye, 0, sessionToken_, ++seq_, false, nullptr, 0, bye, sizeof(bye))) {
            udp_socket_sendto(&impl_->sock, &impl_->target, bye, static_cast<int>(sizeof(bye)));
        }
    }
    connected_ = false;
    sessionToken_ = 0;
    seq_ = 0;
    secureErase(sessionKey_.data(), sessionKey_.size());
    impl_.reset();
}

bool Sender::sendEvents(const LanEvent* events, std::size_t count) noexcept {
    if (!connected_ || !impl_ || !impl_->open) return false;
    std::uint8_t packet[kHeaderSize + maxEventsPerPacket * kEventSize + kTagSize];
    const std::size_t len = sealInputPacket(sessionKey_.data(), sessionToken_, ++seq_, events, count, packet, sizeof(packet));
    if (!len) return false;
    return udp_socket_sendto(&impl_->sock, &impl_->target, packet, static_cast<int>(len)) == static_cast<int>(len);
}

bool Sender::sendMouseMove(std::int16_t dx, std::int16_t dy) noexcept {
    if (!dx && !dy) return true;
    LanEvent ev{};
    ev.kind = EventKind::mouseMove;
    ev.a = static_cast<std::uint16_t>(dx);
    ev.b = static_cast<std::uint16_t>(dy);
    return sendEvents(&ev, 1);
}

bool Sender::sendMouseButton(std::uint8_t button, bool down) noexcept {
    LanEvent ev{};
    ev.kind = EventKind::mouseButton;
    ev.button = button;
    ev.down = down ? 1u : 0u;
    return sendEvents(&ev, 1);
}

bool Sender::sendMouseWheel(std::int16_t dx, std::int16_t dy) noexcept {
    if (!dx && !dy) return true;
    LanEvent ev{};
    ev.kind = EventKind::mouseWheel;
    ev.a = static_cast<std::uint16_t>(dx);
    ev.b = static_cast<std::uint16_t>(dy);
    return sendEvents(&ev, 1);
}

bool Sender::sendKey(std::uint16_t vk, std::uint16_t scan, std::uint8_t modifiers, bool down) noexcept {
    LanEvent ev{};
    ev.kind = EventKind::keyState;
    ev.down = down ? 1u : 0u;
    ev.modifiers = static_cast<std::uint8_t>(modifiers & 7u);
    ev.a = vk;
    ev.b = scan;
    return sendEvents(&ev, 1);
}

bool Sender::sendReleaseAll() noexcept {
    LanEvent ev{};
    ev.kind = EventKind::releaseAll;
    return sendEvents(&ev, 1);
}

bool Sender::ping(unsigned timeoutMs, double& rttMsOut) noexcept {
    if (!connected_ || !impl_ || !impl_->open) return false;
    const std::uint32_t sentUs32 = static_cast<std::uint32_t>(opennow_clock_us());
    LanEvent ev{};
    ev.kind = EventKind::ping;
    ev.a = static_cast<std::uint16_t>(sentUs32 & 0xffffu);
    ev.b = static_cast<std::uint16_t>((sentUs32 >> 16) & 0xffffu);
    if (!sendEvents(&ev, 1)) return false;
    const std::uint64_t expectedSeq = seq_;
    const std::uint64_t deadline = opennow_clock_us() + static_cast<std::uint64_t>(timeoutMs) * 1000ull;
    std::uint8_t buf[128];
    while (true) {
        const auto now = opennow_clock_us();
        if (now >= deadline) return false;
        const int waitMs = static_cast<int>(std::min<std::uint64_t>(50, (deadline - now + 999) / 1000));
        if (udp_socket_wait(&impl_->sock, waitMs) <= 0) continue;
        Address from{};
        const int n = udp_socket_recvfrom(&impl_->sock, &from, buf, static_cast<int>(sizeof(buf)));
        if (n != static_cast<int>(kPongSize)) continue;
        std::uint8_t cnt = 0;
        std::uint64_t pongSeq = 0;
        std::uint8_t echo[4]{};
        std::size_t plainLen = 0;
        if (!openFrame(sessionKey_.data(), kTypePong, sessionToken_, true, buf, static_cast<std::size_t>(n),
                       cnt, pongSeq, echo, sizeof(echo), plainLen)) {
            continue;
        }
        if (plainLen == 4 && pongSeq == expectedSeq) {
            const std::uint32_t echoed = static_cast<std::uint32_t>(getLe16(echo)) |
                                         (static_cast<std::uint32_t>(getLe16(echo + 2)) << 16);
            if (echoed == sentUs32) {
                const std::uint32_t elapsedUs = static_cast<std::uint32_t>(opennow_clock_us()) - sentUs32;
                rttMsOut = static_cast<double>(elapsedUs) / 1000.0;
                return true;
            }
        }
    }
}

} // namespace opennow::lan
