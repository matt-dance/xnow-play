# OpenNOW Xbox test app

An unofficial GeForce NOW client for Xbox Series X|S in Dev Mode. This first version exists to prove the
hard parts: sign in, pick a game, and play it with sound and a controller.

Not affiliated with NVIDIA or Microsoft. It identifies itself to GeForce NOW as a Windows browser, as the other
OpenNOW clients do, so use it at your own account's risk.

## Install on the console

1. Put the console in [Dev Mode](https://learn.microsoft.com/windows/uwp/xbox-apps/devkit-activation) and note the
   address Dev Home shows for remote access.
2. Download `OpenNOWXbox-<n>` from the latest successful run under **Actions** and unzip it.
3. Open `https://<console address>:11443` in a browser, choose **Add** on the Home page, select
   `OpenNOWXbox.msix`, then add the `VCLibs` file as a dependency.
4. Start **OpenNOW Xbox Test** from Dev Home. A newer build installs over the old one and keeps your sign-in.

| Button | Action |
| --- | --- |
| D-pad or left stick | Move through the six-column cover grid |
| A | Sign in, play the selected game |
| B | Cancel the queue, leave an error, or sign out when login recovery offers it |
| Menu (library) | Settings |
| LB / RB | Previous / next library page |
| Hold View + Menu | Leave the game and end the cloud session |
| Hold View (library) | Sign out |

The library shows up to two rows of six games. Move down to scroll within a page. LB and RB fetch adjacent
pages. The focused title and store appear above the grid. You can launch while covers load. Missing artwork
falls back to a text tile. Cover requests go to NVIDIA's image host without account credentials.

## Settings

Changes are saved at once and used by the next game you start.

| Setting | Values |
| --- | --- |
| Preset | Most compatible, Balanced, Best. Series S: 1080p60, 1080p120, 1440p60. Series X: 1080p60, 1440p60, 1440p120 |
| Resolution | 720p, 1080p, 1440p |
| Frame rate | 30, 60, 120 FPS |
| Maximum bitrate | 5 to 100 Mb/s |
| Video codec | Automatic, H.264 (up to 1080p60), HEVC |
| Data center | Automatic, or any NVIDIA offers your account, with measured delay |
| Also | Stick dead zone, vibration, stream statistics |

Only choices that the console, display and GeForce NOW plan allow can be selected. The presets are starting points
that have not been measured on hardware yet. 120 FPS asks the console for a 120 Hz mode while a game is on screen.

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
- No keyboard, mouse or search.
- One controller.
- Plans whose queue shows ads cannot start a game, because the app does not play them.
- If the app is killed, it retries cleanup of its recorded session when the owner signs back in.
  It does not stop sessions discovered on other devices.

## License

[GPL-3.0-or-later](LICENSE), like both projects it builds on. Notices are in `licenses/`.
