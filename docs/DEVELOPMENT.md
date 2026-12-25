# Development guide

How XNOW Play is put together, how to build and debug it, and what has already gone wrong once. Read the
[README](../README.md) first. Run every command from the repository root.

## How the front end is divided

| File | Job |
| --- | --- |
| `xbox/navigation.*`, `ui_state.hpp`, `library_grid.hpp` | What each button does in the menus. Portable, tested by `app_test` |
| `xbox/pad_gate.hpp` | What the game may see of the controller. Portable, tested by `core_test` |
| `xbox/interface.*` | Draws every screen with Direct2D. It knows nothing of the swap chain, so `ui-shots` can draw it on a PC |
| `xbox/covers.*` | Two workers and a four-image queue in `cover_queue.cpp`. Discard obsolete requests and retry transient failures |
| `xbox/renderer.*` | Swap chain, video, artwork upload and presenting |
| `xbox/main.cpp` | Window, input thread, main loop, suspend and resume |

- `App` updates `snapshot()` within the call for launching, ending and loading, because its worker can be busy with a
  request for seconds. Keep it that way, or buttons feel dead.
- Covers are 628x888 and wide artwork is 16:9. Tiles have those shapes, so nothing is cropped. The made-up artwork
  has a white line near its edge; if a side of it is missing on a screen, that screen cuts artwork off.
- While streaming, the loop presents only for a new picture, a changed overlay, or after 500 ms without either.
- CI draws every screen with made-up games and uploads them as `screens-<run>`. **Look at them after changing
  `interface.cpp`**; they are the only way to see the interface without a console.
- Keep content inside x 96 to 1824 and y 54 to 1026, because TVs can cut off the edges.

## Where it stands

| Area | State | Evidence |
| --- | --- | --- |
| NVIDIA sign-in (device code + QR), token refresh, saved login | Works | Mac client, real account |
| Library, launch, queue, session cleanup | Works | Mac client; `SESSION ended` confirmed every run |
| WebRTC stream: ICE, DTLS-SRTP, SCTP data channels | Works | Mac client |
| 1080p60 H.264, 30 Mb/s | Works: steady 60 fps, nothing lost, clean picture | Mac client |
| Native NVST 3840×2160 at 120 FPS | 15 s capture, 1,589 HEVC Main 10 frames, decoded offline without errors, session released | Mac CLI, file sink |
| Native NVST 1440p120 HEVC, 100 Mb/s | Works: steady 120 FPS, 1,597 frames, none lost, no B-frames, decoded offline without errors | Mac CLI, file sink |
| Native NVST 1080p60 and 720p60 H.264 | Work: 60 FPS, 606 and 487 frames, decoded offline without errors | Mac CLI, file sink |
| Native NVST 1080p120 HEVC | **Fails, 3 of 3**, see "Native and WebRTC" | Mac CLI |
| Fallback from NVST to WebRTC | Worked 2 of 2 at 1080p120: native session ended first, then 120 FPS over WebRTC | Mac CLI |
| WebRTC 1440p120 HEVC Main10, 75 Mb/s | Works: steady 120 fps, 3,604 frames, no errors | Mac client |
| Opus stereo audio | Arrives and decodes; real sound in the recording | Mac client |
| Plan limits (MES subscription) | Works: an Ultimate plan lists 80 profiles, up to 5120x2880 at 360 FPS | Mac client |
| Data center list and delay | Works: 24 regions, nearest 22 to 28 ms (US West) | Mac client |
| Core on Windows (MSVC) | See the latest test results | `core-tests` job |
| Xbox package | Builds | `xbox` job |
| Series S gameplay | Playable: Diablo IV, Starfield, Path of Exile 2 | Played on a console, up to build 20 |
| Series X | Not tried | |

## Layout

| Path | What it is |
| --- | --- |
| `core/src`, `core/libpeer` | Sign-in, catalog, sessions, signaling, WebRTC. From [OpenNOW-PS5](https://github.com/OpenCloudGaming/OpenNOW-PS5) at `403a630` (GPL-3.0). Commit `efbc5b2` holds those files unmodified, so `git diff efbc5b2 -- core` shows every local change |
| `core/src/classic_*`, `tests/classic_*` | Native NVST protocol and tests from OpenNOW-PS5 `403a630`, adapted for this app. `native_transport.*` connects the WebSocket, UDP and media sinks |
| `core/src/app.*` | New. The `App` worker thread that drives login, library, launch, stream and cleanup. Front ends read `snapshot()` and post commands |
| `core/src/preferences.*` | New. Settings model: limits per console, display and plan; presets; saving to `settings.txt` |
| `core/src/stream/media.*` | New. Codec-neutral pipeline (compressed queue, keyframe recovery, decode thread) with `VideoSink` and `AudioSink` interfaces |
| `core/src/platform.*`, `secure_store.*` | New. Clock, entropy, log, paths. The login file is sealed with DPAPI on Windows and is a 0600 file elsewhere |
| `core/compat/win` | POSIX header stand-ins for Windows (pthread on SRWLOCK, Winsock headers) |
| `xbox/` | UWP app (CoreApplication, no XAML). Its front end is described above. Also `video_decoder.*` FFmpeg D3D11VA, `audio_output.*` XAudio2, `console.*` model detection and HDMI modes, `video.hlsl` NV12/P010 to RGB |
| `cli/main.cpp` | Mac/desktop client: same core, writes `state/video.h264` or `.hevc` and `state/audio.pcm` |
| `tests/` | `app_test` (offline login, session cleanup, expiry, account changes, logging and menu navigation), `ui_shots.cpp` (draws the review screens, Windows only), `core_test` (settings, store, controller, media, sockets, lifecycle, plan parsing), `peer_test` (two real peers over UDP, plus a wrong-fingerprint refusal), `rtp_layout_test` |
| `vcpkg-overlays/` | `mbedtls` with DTLS-SRTP enabled; `ffmpeg` from moonlight-xbox (adds a D3D11 decode fix) |
| `triplets/` | `x64-uwp-release` (Xbox), `x64-windows-check` (CI tests) |
| `.github/workflows/build.yml` | Two jobs. The `xbox` job uploads the artifact `XNOW-Play-<run>` holding `XNOW-Play.msix` and `Microsoft.VCLibs.x64.14.00.appx`; the `core-tests` job uploads `screens-<run>` |

## Building

**Mac** (the CLI and the tests):

```sh
git clone https://github.com/microsoft/vcpkg .vcpkg
git -C .vcpkg checkout 0cd8f102740ded67d1f23db399054666f3b95c90   # vcpkg.json's builtin-baseline
.vcpkg/bootstrap-vcpkg.sh -disableMetrics
brew install cmake ninja pkgconf
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DVCPKG_TARGET_TRIPLET=arm64-osx-release \
  -DCMAKE_TOOLCHAIN_FILE=.vcpkg/scripts/buildsystems/vcpkg.cmake
cmake --build build && ctest --test-dir build --output-on-failure
```

A new dependency build cancelled by a second push loses its cache, so let it finish first.

Run the tests under `-fsanitize=address,undefined` and `-fsanitize=thread` after changing threads or buffers. Both
were clean at the last change.

**Xbox:** push to any branch and the `xbox` job builds it. The first dependency build takes about 15 minutes;
after that the vcpkg binary cache makes a run take about 3 minutes. The package version is `0.0.<run number>.0`,
so Device Portal upgrades in place and keeps the saved login. That depends on the `Identity`
in the manifest (Name `XNOW` and its Publisher), so never change those; CI checks them. People see the name
XNOW Play; the package, `xnow.log` and `xnow-cli` keep the short name. Each run signs with a new throwaway
certificate, which Dev Mode accepts.

**Checking Xbox code before pushing** (optional, saves CI round trips):

- [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) (macOS universal release) supplies the Windows SDK headers.
- [C++/WinRT](https://github.com/microsoft/cppwinrt) built with CMake, run on `Windows.winmd` from
  `microsoft/windows-rs` `crates/libs/default/`, produces the `winrt/` headers.
- Then run `x86_64-w64-mingw32-clang++ -std=c++20 -fsyntax-only -Wall -Wextra` with `-DWIN32_LEAN_AND_MEAN
  -DNOMINMAX -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00`, `-Icore/compat/win -Icore/src -Icore/libpeer
  -Icore/src/vendor -Ixbox`, the C++/WinRT and FFmpeg headers, and stub `video_vs.h` / `video_ps.h` that define
  `g_VideoVS[]` and `g_VideoPS[]`, on each `xbox/*.cpp`.
- A full mingw build of the core plus CLI also works, with vcpkg triplet `x64-mingw-static-release`.

This catches compile errors only. MSVC, UWP linking and packaging are tested only in CI.

## Debugging on the console

- Log: Device Portal (`https://<console>:11443`) > File Explorer > LocalAppData > `XNOW` >
  LocalState > `xnow.log`, with three older logs in `xnow.log.prev`, `xnow.log.prev2` and `xnow.log.prev3`. Tags include `MENU`, `APP`, `DEVICE`,
  `D3D11`, `PLAN`, `LAUNCH`, `STREAM`, `ICE`, `VIDEO`, `DECODER`, `FFMPEG`, `RENDER`, `AUDIO`, `DISPLAY`,
  `ART`, `STATS`, `SESSION`, `MEMORY`, `FATAL`.
- Keep `account.bin` and `session.bin` private. They contain NVIDIA tokens and session or account identifiers.
- If the app disappears, read the end of the log. `APP window closed` or `APP exit`: the system or the user closed it.
  `FATAL`: an error nothing caught. `RENDER failed` followed by `RENDER starting again`: drawing failed and the app
  rebuilt its graphics. An abrupt end alone does not identify the cause. Check Device Portal for a crash dump.
- The private CI artifact `XNOW-map-<run>` holds the Release linker map for that exact package. For an XNOW
  offset other than zero, add it to the preferred load address and compare the result to the Rva+Base column.
  A zero offset indicates a fault outside XNOW.exe. Check the thread phase, last MENU and MEMORY entries too.

## Native and WebRTC

- `streamSettings` picks the engine: 4K is NVST only, 120 FPS below 1440p is WebRTC only, everything else is
  automatic unless the player chose WebRTC only.
- Automatic runs `launchNative` first. WebRTC takes over only if no picture was shown, the player did not cancel and
  the native session is confirmed gone. It does not take over when the same refusal would follow (another active
  session, no access, queue ads, rate limit) or when it is unclear whether NVIDIA created a session.
  See `Result::mayFallBack`.
- A fallback costs two game starts. `nativeFailed` remembers the mode until the app closes, so it happens once.
- **1080p120 over NVST:** RTSP, DTLS, audio and input all come up, then the server ends the session with code
  `0x800e8605` before the first video packet. The same at 50 and 100 Mb/s. 1440p120 and 1080p60 use the same code and
  work. The cause is unknown. 720p120 was not tried and is treated the same.
- **Request limits.** About six game starts in four minutes gave HTTP 429, and sign-in was throttled too. Keep live tests
  few and minutes apart; they use a real account. A failing sign-in is retried after 30 s, then 1, 2, 4 and 5 minutes
  while NVIDIA answers with errors.

## How a game ends

- The player can quit inside the game, so a lost connection is not an error by itself. `Stream` notes whether the
  server closed the connection. Otherwise `Cloud::checkSession` asks NVIDIA whether the session is over. Only a
  session that is still running is shown as a lost connection. The native path asks the same question.
- An exception in the `App` worker stops the stream, ends the session and shows an error. It does not close the app.

## Rules this code follows

- Keep tokens, session IDs, network addresses and response bodies out of logs. libpeer runs at `LOG_LEVEL=1`,
  because its info level prints addresses.
- The app records its own session in `session.bin` and retries cleanup when the owner signs in again.
  Never call DELETE on a session found by recovery that this app did not record.
- DTLS identity is the certificate fingerprint from the SDP, checked in `dtls_srtp_handshake`. `tests/peer_test`
  proves a wrong fingerprint is refused. Keep it that way.
- The CLI's `state/` folder is git-ignored and holds a plain-text login. Never commit it.
- GPL-3.0-or-later. Keep upstream SPDX headers, `licenses/` and `THIRD_PARTY_NOTICES.md`.

## Problems already found and fixed (do not reintroduce)

| Problem | Fix |
| --- | --- |
| mbedTLS 3.6 aborts a DTLS client with no host name (`-0x5D80`) | `mbedtls_ssl_set_hostname(ssl, NULL)` in `dtls_srtp_init` |
| `audio::Receiver::pop` cleared 8 channels into a stereo buffer: memory corruption, crash on stream end | Clears `grain * outputChannels_`; guarded by a test |
| Plan list was capped at 24 profiles, hiding 120 FPS on Ultimate | `Subscription::maxProfiles` is now 256 |
| libpeer's DTLS server reset its state every poll | Non-blocking server path. The app is always the client; the server role is only for tests |
| MSVC lacks `__BYTE_ORDER__`; C atomics need `/experimental:c11atomics` | Set in `CMakeLists.txt` |
| Winsock not started before libpeer's first socket | `WSAStartup` once in `udp_socket_open` |
| `select()` timeouts round up to 15.6 ms on Windows | `udp_socket_wait` uses a high-resolution waitable timer |
| UDP sockets fail with `WSAECONNRESET` after an ICMP reply | `SIO_UDP_CONNRESET` off; such reads return 0 |
| FFmpeg's CMake module looks for `mfplat` and fails under UWP | Link `avcodec`/`avutil` directly in `xbox/CMakeLists.txt` |
| `fxc.exe` is not on the CI PATH | Found under the Windows Kits folder |
| `volatileaccessu.lib` link error | App and libraries both use SDK 10.0.26100.0 |
| Building with SDK 26100 raised the package's `MinVersion` | `CMAKE_VS_WINDOWS_TARGET_PLATFORM_MIN_VERSION=10.0.17763.0`; CI fails if it rises again |
| The library is ordered by last played, so game numbers change | The CLI's `--game` takes part of a title |
| Quitting inside a game was shown as a WebRTC error | See "How a game ends". `app_test` covers the session check, `peer_test` a server that leaves first |
| An exception while drawing closed the app | `guardedStep` in `xbox/main.cpp` retries, and rebuilds the renderer if the device is lost or drawing fails for 5 seconds. A rebuild ends the running game. A fourth rebuild without a healthy minute in between gives up and closes the app |
| Covers were cropped, and looked rough because `BitmapTransform` picks single pixels by default | Tiles have the shape of the artwork; `covers.cpp` scales with `Fant` |
| Original artwork is up to 4K and over 1 MB per image | `covers.cpp` asks NVIDIA's image server for a smaller copy (`;f=jpg;w=480` or `w=960`) and falls back to the original |

## Known gaps and risks

- **Hardware unknowns.** Verify HEVC surface sampling, P010 colour conversion, the Dev Mode memory
  allowance with `hevcPlayback`, 120 Hz switching and suspend/resume. Suspend destroys the `App` and
  attempts to end the session. Resume creates a fresh `App`.
- **Losing the graphics device** makes the app rebuild its renderer. That has not been seen working on a console yet.
- **Build 20 closed by itself** shortly after a game was quit. The cause is unconfirmed; failed drawing during the
  HDMI mode switch is the main suspect. If it happens again, start with the end of `xnow.log`.
- **Quitting inside a game** has not been tried against a real session since that code changed.
- **Presets need measurements.** On Series X, Best prefers 4K if the plan and display support it.
  Separate 4K60 and 1080p120 entries do not count as 4K120. Manual requests bypass HDMI limits only.
- **Native playback** below 4K, including H.264, has not been tried on a console. The worker records the
  native session before polling and retries failed cleanup using its native identity. The same video and
  audio sinks handle both engines. Do not enable upstream protocol traces in production logs.
- **Hardware check.** Try 4K60 first, then 4K120. Compare the Quick Menu stream, HDMI and shown FPS
  against the DEVICE, DISPLAY, STREAM and NVST log lines. Check the controller, sound, end game and
  restoration of the original display mode. A file capture measures delivery only.
- **Remaining features** include HDR output, keyboard and mouse, multiple controllers, surround and ad playback.
- **Account risk.** The WebRTC path uses a browser identity and native NVST uses a Windows client identity.
- **Upstream drift:** NVIDIA changes its service without notice; it restricted WebRTC seats to browser identities
  on 2026-10-27. Fixes usually land first in OpenNOW-PS5 or OpenNOW; compare against them.
