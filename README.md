# XNOW Play

XNOW Play is an unofficial GeForce NOW client for Xbox Series X|S in Dev Mode, built around the
controller and low input delay. You need your own GeForce NOW account and a console in Dev Mode.

> XNOW Play is a separate project. It builds on code from [OpenNOW](https://github.com/OpenCloudGaming/OpenNOW), whose
> authors neither make nor support it. It is not affiliated with NVIDIA or Microsoft either.
>
> It uses a Windows browser identity for WebRTC and a native Windows identity for NVST. NVIDIA may restrict
> unofficial clients. You use it at your own account's risk.

**Status: early testing.** The interface, HDR10, native NVST, and LAN keyboard & mouse support have been built and
tested on Series S and desktop; broader Series X and TV testing is welcome.

## Install on the console

1. Put the console in [Dev Mode](https://learn.microsoft.com/windows/uwp/xbox-apps/devkit-activation) and note the
   address Dev Home shows for remote access.
2. Download the latest release from **Releases** (or, for bleeding-edge development builds, download `XNOW-Play-<n>`
   from the latest successful run under **Actions** and unzip it).
3. Open `https://<console address>:11443` in a browser, choose **Add** on the Home page, select
   `XNOW-Play.msix`, then add the `VCLibs` file (`Microsoft.VCLibs.x64.14.00.appx`) as a dependency.
4. Start **XNOW Play** from Dev Home. Newer builds install over the old one and keep your sign-in.

## Controls

| Button | In the menus |
| --- | --- |
| D-pad or left stick | Move; hold to keep moving |
| A / B | Play or select / back |
| LB / RB | Switch between My Favorites, My Library, All Games, Search and Settings |
| LT / RT | Previous / next page of games |
| X / Y | Game details (including store picker for multi-store titles) / Search |
| View / Menu | Account and sign-out / Settings |

| Button | While playing |
| --- | --- |
| Tap View + Menu | Quick Menu: delay, frame rate, statistics, Display sync, Network KBM, end the game |
| Hold View + Menu (1.5 s) | End the game and the cloud session |

Everything else goes to the game. While the Quick Menu is open, the game sees a controller at rest. Search uses the
native Xbox on-screen keyboard. Games can be started while covers load; covers come from NVIDIA's image host and are
requested without your credentials.

## Settings

Changes are saved at once. Picture settings apply to the next game you start, the others right away.

| Setting | Values |
| --- | --- |
| Preset | Most compatible, Balanced, Best. Series S: 1080p60, 1080p120, 1440p60. Series X up to 4K120 depending on HDMI and plan |
| Resolution | 720p, 1080p, 1440p, 2160p (4K) |
| Frame rate | 30, 60, 120 FPS |
| Maximum bitrate | 5 to 100 Mb/s |
| Video codec | Automatic, H.264 (up to 1080p60), HEVC |
| HDR | Automatic, On, Off (HDR10 over HEVC when supported by your TV and plan) |
| Connection | Automatic (NVIDIA's native connection first, WebRTC if it cannot start) or WebRTC only |
| Data center | Automatic, or any NVIDIA offers your account, with measured delay |
| Display sync | VSync, VSync at 120 Hz, VRR |
| Network KBM | Off / On: encrypted local-network UDP bridge for a computer's keyboard & mouse (`xnow-kbm`, 4-digit PIN; press `X` to rotate PIN) |
| Also | Stream statistics, menu sounds, stick dead zone, vibration |

**To test 4K120**, select **3840 x 2160**, then **120 FPS** with **Automatic (HEVC)**. This sets a
100 Mb/s ceiling. 4K always uses NVIDIA's native connection (NVST) and has no WebRTC fallback.
The GeForce NOW plan must include the combination. The game and server may deliver fewer frames.

**Connection** on Automatic tries NVST first and switches to WebRTC by itself if no picture arrives, which can
take up to a minute. That mode then starts over WebRTC directly until the app is closed. 120 FPS below 1440p
always uses WebRTC. Choose **WebRTC only** if games start slowly or the picture is not right.

Settings shows the current HDMI output and the 120 Hz modes Xbox reports. Presets take those modes into
account. Manual stream choices remain available even when the TV reports only 60 Hz. Open the Quick Menu
with View + Menu to compare the negotiated stream, measured frame rate and HDMI output. A 60 Hz output
can show at most 60 distinct frames per second.

**Display sync** decides how soon a frame reaches the TV. It does not change the picture quality of the stream.

- **VSync**: no tearing, works on every TV.
- **VSync at 120 Hz**: no tearing. The TV refreshes twice as often, so frames wait less, even in 60 FPS games. Listed
  only when the TV reports a 120 Hz mode.
- **VRR**: least delay, because each frame is shown when it is ready. Unless VRR is on in the TV and in the console's
  settings, the picture can tear.

**Logs:** in Device Portal, open File Explorer > LocalAppData > XNOW > LocalState > `xnow.log`.
The preceding three runs are kept as `xnow.log.prev`, `xnow.log.prev2` and `xnow.log.prev3`. Logs leave out tokens, session IDs and addresses.

## Keyboard & mouse (`xnow-kbm`)

You can forward a PC, Mac, or Linux machine's keyboard and mouse to XNOW Play over your local network with
ChaCha20-Poly1305 authenticated encryption:

1. Turn **Network KBM** **On** in XNOW Play's Settings or Quick Menu, and note the 4-digit PIN (press `X` on the row to rotate it).
2. Download `xnow-kbm` for your OS from **Releases** (or build it from source below) and run it on the same LAN:

```sh
xnow-kbm                        # auto-discovers Xbox on UDP 47999 and prompts for the PIN
xnow-kbm --host 192.168.1.50    # skip discovery and connect directly
xnow-kbm --ping                 # measure encrypted LAN round-trip delay and exit
```

- **Release capture & quit:** press **Right-Ctrl + Esc** on Windows/Linux, or **Control + Option + Esc** on macOS.
- **Permissions:** macOS requires granting Accessibility permission to your terminal under
  *System Settings > Privacy & Security > Accessibility*; Linux reads `/dev/input/event*` via `evdev` (add your user to
  the `input` group).

## Build and try the core on macOS or Linux

`xnow-cli` runs the same sign-in, launch and transport code and saves the received video. `xnow-kbm` is built alongside it.

```sh
git clone https://github.com/microsoft/vcpkg .vcpkg && .vcpkg/bootstrap-vcpkg.sh -disableMetrics
brew install cmake ninja pkgconf   # on macOS; on Ubuntu/Debian use apt-get install cmake ninja-build pkg-config
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DVCPKG_TARGET_TRIPLET=arm64-osx-release \
  -DCMAKE_TOOLCHAIN_FILE=.vcpkg/scripts/buildsystems/vcpkg.cmake
cmake --build build && ctest --test-dir build --output-on-failure
build/xnow-cli                        # sign in, then list your library
build/xnow-cli --game "slime rancher" --seconds 30  # stream one game to state/video.h264
build/xnow-cli --regions              # data centers and their delay
build/xnow-cli --height 1440 --fps 120 --mbps 75   # remembered for the next game
build/xnow-cli --height 2160 --fps 120 --mbps 100 --codec hevc --game "slime rancher" --seconds 15
build/xnow-cli --engine webrtc         # or auto, the default
ffplay state/video.hevc
```

On Linux, pass `-DVCPKG_TARGET_TRIPLET=x64-linux` (or `arm64-linux`). To build only `xnow-kbm` without the streaming
dependencies, pass `-DXNOW_KBM_ONLY=ON` (requires only Mbed TLS).

Every `--game` run starts a real cloud session. NVIDIA refuses starts for a while after several in a few
minutes, so leave time between runs.

On desktop the login is a plain file, `state/account.bin`, that only you can read (`0600`). On Xbox it is encrypted with DPAPI.

## Layout

- `core/src`, `core/libpeer`: sign-in, catalog, sessions, signaling and WebRTC, from
  [OpenNOW-PS5](https://github.com/OpenCloudGaming/OpenNOW-PS5) at `403a630`. The initial WebRTC import is in `cb6344b`.
  The native NVST files (`classic_*`) and tests were added later from the same upstream revision. `app.cpp`,
  `platform.*`, `secure_store.*`, `input/lan_input.*` and `stream/media.*` are new here. The code keeps the `opennow`
  namespace so it stays easy to compare with OpenNOW.
- `core/compat/win`: small stand-ins for the POSIX headers.
- `xbox`: the UWP app (Direct3D 11, Direct2D, FFmpeg D3D11VA, XAudio2, native Xbox keyboard).
- `cli`: desktop CLI test client (`xnow-cli`).
- `tools`: companion desktop tools (`xnow-kbm` encrypted LAN keyboard & mouse sender).
- `vcpkg-overlays/ffmpeg`: from [moonlight-xbox](https://github.com/TheElixZammuto/moonlight-xbox), whose decoder
  setup this app follows.

## Known limits

- Stereo audio only (no surround sound yet). HDR10 requires HEVC and an HDR10 TV.
- WebRTC goes up to 1440p120. The native connection (NVST) does not work at 1080p120.
- Keyboard and mouse work over the encrypted local-network bridge (`Network KBM` + `xnow-kbm`); direct USB mouse capture on Xbox is not wired yet.
- One controller.
- Plans whose queue shows ads cannot start a game, because the app does not play them.
- If the app is killed, it retries cleanup of its recorded session when the owner signs back in.
  It does not stop sessions discovered on other devices.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md), [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md), and the
[development guide](docs/DEVELOPMENT.md). Report security problems as described in [SECURITY.md](SECURITY.md).

## Credits and license

XNOW Play exists because of [OpenNOW](https://github.com/OpenCloudGaming/OpenNOW),
[OpenNOW-Switch](https://github.com/OpenCloudGaming/OpenNOW-Switch),
[OpenNOW-PS5](https://github.com/OpenCloudGaming/OpenNOW-PS5) and
[moonlight-xbox](https://github.com/TheElixZammuto/moonlight-xbox). What came from where is listed in
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

XNOW Play is licensed under [GPL-3.0-or-later](LICENSE). GeForce NOW and Xbox are trademarks of their owners. Game artwork
is loaded from NVIDIA while the app runs and is not part of this repository.
