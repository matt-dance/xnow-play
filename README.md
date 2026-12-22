# OpenNOW Xbox test app

An unofficial GeForce NOW client for Xbox Series X|S in Dev Mode. This first version exists to prove the
hard parts: sign in, pick a game, and play it at 1080p60 with sound and a controller.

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
| A | Sign in, play the selected game |
| B | Cancel the queue, leave an error |
| LB / RB | Previous / next library page |
| Hold View + Menu | Leave the game and end the cloud session |
| Hold View (library) | Sign out |

**Logs:** in Device Portal, open File Explorer > LocalAppData > OpenNOW.Xbox.Test > LocalState > `opennow.log`.
`opennow.log.prev` is the run before. Logs leave out tokens, session IDs and addresses.

## Try the core on a Mac

`opennow-cli` runs the same sign-in, launch and transport code and saves the received video.

```sh
git clone https://github.com/microsoft/vcpkg .vcpkg && .vcpkg/bootstrap-vcpkg.sh -disableMetrics
brew install cmake ninja pkgconf
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DVCPKG_TARGET_TRIPLET=arm64-osx-release \
  -DCMAKE_TOOLCHAIN_FILE=.vcpkg/scripts/buildsystems/vcpkg.cmake
cmake --build build && build/core-test
build/opennow-cli                        # sign in, then list your library
build/opennow-cli --game 0 --seconds 30  # stream one game to state/video.h264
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

- H.264 1080p60 SDR and stereo only. No HEVC, HDR, 4K, keyboard, mouse, search or box art.
- One controller.
- Plans whose queue shows ads cannot start a game, because the app does not play them.
- A cloud session is ended when you leave a game, or on the next start if the app was killed first. The app never
  ends a session it did not start.

## License

[GPL-3.0-or-later](LICENSE), like both projects it builds on. Notices are in `licenses/`.
