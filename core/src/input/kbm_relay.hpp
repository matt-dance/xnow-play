// SPDX-License-Identifier: GPL-3.0-or-later
// Drains InputQueue into protocol-v3 wire packets for Classic NVST, tracking held keys and mouse
// buttons so cancel or stream end always releases every pressed input cleanly.
#pragma once
#include "input_queue.hpp"
#include "../stream/input_wire.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

namespace opennow {

class KbmWireRelay {
public:
    explicit KbmWireRelay(int sensitivityPercent = 100) noexcept
        : sensitivity_(std::clamp(sensitivityPercent, 10, 400)) {}

    unsigned drain(InputQueue& queue, std::uint64_t stamp, int protocol, bool final,
                   std::vector<wire::Bytes>& out) {
        unsigned emitted = 0;
        if (final) {
            queue.clear();
            return releaseAll(stamp, protocol, out);
        }
        if (queue.takeCancel()) {
            emitted += releaseAll(stamp, protocol, out);
        }
        InputEvent e{};
        while (queue.take(e, true)) {
            switch (e.kind) {
            case InputEvent::Kind::cancel:
                emitted += releaseAll(stamp, protocol, out);
                break;
            case InputEvent::Kind::move:
                while (e.dx || e.dy) {
                    const int x = std::clamp(e.dx, -32768, 32767);
                    const int y = std::clamp(e.dy, -32768, 32767);
                    out.push_back(wire::mouseMove(static_cast<std::int16_t>(x), static_cast<std::int16_t>(y),
                                                  protocol, stamp, sensitivity_));
                    ++emitted;
                    e.dx -= x;
                    e.dy -= y;
                }
                break;
            case InputEvent::Kind::wheel:
                out.push_back(wire::mouseWheel(static_cast<std::int16_t>(e.dx), static_cast<std::int16_t>(e.dy),
                                               protocol, stamp));
                ++emitted;
                break;
            case InputEvent::Kind::button:
                if (e.button >= 1 && e.button <= 5) {
                    const auto bit = static_cast<std::uint8_t>(1u << e.button);
                    if (e.down != ((mouseHeld_ & bit) != 0)) {
                        out.push_back(wire::mouseButton(e.down, e.button, protocol, stamp));
                        ++emitted;
                        mouseHeld_ ^= bit;
                    }
                }
                break;
            case InputEvent::Kind::keyState: {
                unsigned at = 0;
                while (at < physicalHeld_ &&
                       (physicalKeys_[at].vk != e.key.vk || physicalKeys_[at].scan != e.key.scan)) {
                    ++at;
                }
                const bool held = at < physicalHeld_;
                if (e.down && !held && physicalHeld_ < physicalKeys_.size()) {
                    out.push_back(wire::key(true, e.key.vk, e.key.scan, e.key.modifiers, protocol, stamp));
                    ++emitted;
                    physicalKeys_[physicalHeld_++] = e.key;
                } else if (!e.down && held) {
                    out.push_back(wire::key(false, e.key.vk, e.key.scan, e.key.modifiers, protocol, stamp));
                    ++emitted;
                    physicalKeys_[at] = physicalKeys_[--physicalHeld_];
                }
                break;
            }
            case InputEvent::Kind::key:
                out.push_back(wire::key(true, e.key.vk, e.key.scan, e.key.modifiers, protocol, stamp));
                out.push_back(wire::key(false, e.key.vk, e.key.scan, e.key.modifiers, protocol, stamp));
                emitted += 2;
                break;
            }
        }
        return emitted;
    }

    unsigned heldKeys() const noexcept { return physicalHeld_; }
    std::uint8_t heldMouseButtons() const noexcept { return mouseHeld_; }

private:
    unsigned releaseAll(std::uint64_t stamp, int protocol, std::vector<wire::Bytes>& out) {
        unsigned emitted = 0;
        while (physicalHeld_) {
            const auto& k = physicalKeys_[--physicalHeld_];
            out.push_back(wire::key(false, k.vk, k.scan, 0, protocol, stamp));
            ++emitted;
        }
        for (std::uint8_t b = 1; b <= 5; ++b) {
            const auto bit = static_cast<std::uint8_t>(1u << b);
            if (mouseHeld_ & bit) {
                out.push_back(wire::mouseButton(false, b, protocol, stamp));
                ++emitted;
                mouseHeld_ = static_cast<std::uint8_t>(mouseHeld_ & ~bit);
            }
        }
        return emitted;
    }

    int sensitivity_ = 100;
    std::array<KeyStroke, 4 * 16 + 8> physicalKeys_{};
    unsigned physicalHeld_ = 0;
    std::uint8_t mouseHeld_ = 0;
};

} // namespace opennow
