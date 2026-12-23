# OpenNOW for Xbox

An unofficial GeForce NOW client for Xbox Series X|S in Dev Mode, built around the controller and low input delay.

Not affiliated with NVIDIA or Microsoft. It identifies itself to GeForce NOW as a Windows browser, as the other
OpenNOW clients do, so use it at your own account's risk.

## Install on the console

1. Put the console in [Dev Mode](https://learn.microsoft.com/windows/uwp/xbox-apps/devkit-activation) and note the
   address Dev Home shows for remote access.
2. Download `OpenNOWXbox-<n>` from the latest successful run under **Actions** and unzip it.
3. Open `https://<console address>:11443` in a browser, choose **Add** on the Home page, select
   `OpenNOWXbox.msix`, then add the `VCLibs` file as a dependency.
4. Start **OpenNOW** from Dev Home. Builds up to 18 are listed as **OpenNOW Xbox Test**. A newer build installs over
   the old one and keeps your sign-in.

## Controls

| Button | In the menus |
| --- | --- |
| D-pad or left stick | Move; hold to keep moving |
| A / B | Play or select / back |
| LB / RB | Switch between My games, All games, Search and Settings |
| LT / RT | Previous / next page of games |
| X / Y | Details of the selected game / Search |
| View / Menu | Account and sign-out / Settings |

| Button | While playing |
| --- | --- |
| Tap View + Menu | Quick Menu: delay, frame rate, statistics, Display sync, end the game |
| Hold View + Menu (1.5 s) | End the game and the cloud session |

Everything else goes to the game. While the Quick Menu is open, the game sees a controller at rest. Games can be
started while covers load. Covers come from NVIDIA's image host and are requested without your credentials.

## Settings

Changes are saved at once. Picture settings apply to the next game you start, the others right away.

| Setting | Values |
| --- | --- |
| Preset | Most compatible, Balanced, Best. Series S: 1080p60, 1080p120, 1440p60. Series X: 1080p60, 1440p60, 1440p120 |
| Resolution | 720p, 1080p, 1440p |
| Frame rate | 30, 60, 120 FPS |
| Maximum bitrate | 5 to 100 Mb/s |
| Video codec | Automatic, H.264 (up to 1080p60), HEVC |
| Data center | Automatic, or any NVIDIA offers your account, with measured delay |
| Display sync | VSync, VSync at 120 Hz, VRR |
| Also | Stream statistics, stick dead zone, vibration |

Only choices that the console, display and GeForce NOW plan allow can be selected. The presets are starting points
that have not been measured on hardware yet.

**Display sync** decides how soon a frame reaches the TV. It does not change the picture quality of the stream.

- **VSync**: no tearing, works on every TV.
- **VSync at 120 Hz**: no tearing. The TV refreshes twice as often, so frames wait less, even in 60 FPS games. Listed
  only when the TV reports a 120 Hz mode.
- **VRR**: least delay, because each frame is shown when it is ready. Unless VRR is on in the TV and in the console's
  settings, the picture can tear.

**Logs:** in Device Portal, open File Explorer > LocalAppData > OpenNOW.Xbox.Test > LocalState > `opennow.log`.
`opennow.log.prev` is the run before. Logs leave out tokens, session IDs and addresses.

## Try the core on a Mac

`opennow-cli` runs the same sign-in, launch and transport code and saves the received video.

```sh
git clone https://github.com/microsoft/vcpkg .vcpkg && .vcpkg/bootstrap-vcpkg.sh -disableMetrics
brew install cmake ninja pkgconf
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DVCPKG_TARGET_TRIPLET=arm64-osx-release \
  -DCMAKE_TOOLCHAIN_FILE=.vcpkg/scripts/buildsystems/vcpkg.cmake
cmake --build build && ctest --test-dir build --output-on-failure
build/opennow-cli                        # sign in, then list your library
build/opennow-cli --game "slime rancher" --seconds 30  # stream one game to state/video.h264
build/opennow-cli --regions              # data centers and their delay
build/opennow-cli --height 1440 --fps 120 --mbps 75   # remembered for the next game
ffplay state/video.h264
```

On a Mac the login is a plain file, `state/account.bin`, that only you can read. On Xbox it is encrypted with DPAPI.

## Layout

- `core/src`, `core/libpeer`: sign-in, catalog, sessions, signaling and WebRTC, from
  [OpenNOW-PS5](https://github.com/OpenCloudGaming/OpenNOW-PS5) at `403a630`. The first commit has those files
  unmodified, so `git diff efbc5b2 -- core` shows every change. `app.cpp`, `platform.*`, `secure_store.*` and
  `stream/media.*` are new here.
- `core/compat/win`: small stand-ins for the POSIX headers.
- `xbox`: the UWP app (Direct3D 11, FFmpeg D3D11VA, XAudio2).
- `vcpkg-overlays/ffmpeg`: from [moonlight-xbox](https://github.com/TheElixZammuto/moonlight-xbox), whose decoder
  setup this app follows.

## Known limits

- Up to 1440p120 SDR, stereo. 4K and HDR need NVIDIA's native protocol, which is not ported yet.
- No keyboard or mouse.
- One controller.
- If the console resets its graphics driver while the app runs, the app has to be started again.
- Plans whose queue shows ads cannot start a game, because the app does not play them.
- If the app is killed, it retries cleanup of its recorded session when the owner signs back in.
  It does not stop sessions discovered on other devices.

## License

[GPL-3.0-or-later](LICENSE), like both projects it builds on. Notices are in `licenses/`.
