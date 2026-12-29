// SPDX-License-Identifier: GPL-3.0-or-later
// User settings: what can be chosen, what a console, display and plan allow, and how it is saved.
#pragma once
#include "region.hpp"
#include "stream/stream_settings.hpp"
#include "subscription.hpp"
#include <string>
#include <utility>
#include <vector>
namespace opennow {
enum class Console { seriesS, seriesX, other };
struct Device {
    Console console=Console::other;
    bool display120=true,vrr=true; // advertised HDMI modes and support for presenting without waiting
    bool display4k=false,display4k120=false;
    unsigned outputWidth=0,outputHeight=0,outputHz=0;
    bool displayHdr=false,outputHdr=false;
    bool operator==(const Device&) const=default;
};
// automatic: H.264 up to 1080p60, HEVC above it (or when HDR is active).
enum class CodecChoice { automatic, h264, hevc };
// automatic: HDR10 when Xbox reports an HDR10 TV and HEVC is allowed.
enum class HdrChoice { automatic, on, off };
// automatic: native NVST, with WebRTC as the fallback below 4K. 4K exists only over NVST.
enum class EngineChoice { automatic, webrtc };
// Display presentation sync mode while streaming.
enum class SyncMode { vsync, vsync120, vrr };
struct Preferences {
    int height=1080,fps=60,mbps=30;
    CodecChoice codec=CodecChoice::automatic;
    HdrChoice hdr=HdrChoice::automatic;
    EngineChoice engine=EngineChoice::automatic;
    std::string region;                       // empty: NVIDIA chooses
    int deadzone=8;                           // percent
    bool vibration=true,stats=false,sounds=true,remoteInput=false;
    SyncMode sync=SyncMode::vsync;
    bool operator==(const Preferences&) const=default;
};
struct Region { std::string name; unsigned latencyMs=0; bool operator==(const Region&) const=default; };
// Everything a choice depends on.
struct Limits { Device device; Subscription plan; };
enum class Preset { compatible, balanced, best, custom };
// In the order they are listed.
enum class Setting { preset, resolution, frameRate, bitrate, codec, hdr, engine, region, sync, stats, sounds, deadzone, vibration, remoteInput, count };
// False for picture settings, which are part of the request for the next game.
constexpr bool appliesInGame(Setting s) noexcept {return s>=Setting::sync;}

int widthFor(int height) noexcept;
bool usesHdr(const Preferences&,const Device& ={}) noexcept;
bool usesHevc(const Preferences&,const Device& ={}) noexcept;
// Null when the combination can be requested, otherwise why not.
const char* unavailable(const Preferences&,const Limits&) noexcept;
Preferences presetFor(Preset,const Limits&,const Preferences& keep);
Preset currentPreset(const Preferences&,const Limits&);
// Moves one setting to its next (+1) or previous (-1) allowed value. The setting just changed wins: others
// adapt to it. For example, 120 FPS with H.264 chosen moves the codec back to automatic.
void change(Preferences&,Setting,int direction,const Limits&,const std::vector<Region>&);
// Brings any combination (a file from another console, a changed plan) within the limits.
void constrain(Preferences&,const Limits&);
StreamSettings streamSettings(const Preferences&,const Device& ={}) noexcept;
struct SettingRow { std::string name,value; bool operator==(const SettingRow&) const=default; };
std::vector<SettingRow> settingRows(const Preferences&,const Limits&,const std::vector<Region>&);
// One line on what the selected setting does or why it is limited.
std::string settingHelp(Setting,const Preferences&,const Limits&);
const char* consoleName(Console) noexcept;
const char* syncModeName(SyncMode) noexcept;
std::string planName(const Subscription&);  // "Ultimate"; empty until NVIDIA reports it
Preferences loadPreferences(const char* path,const Limits&);
bool savePreferences(const char* path,const Preferences&) noexcept;
}
