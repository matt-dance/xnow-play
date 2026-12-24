# Third-party notices

XNOW Play is licensed under GPL-3.0-or-later (`LICENSE`). It contains or is built with the work below. License texts that
are not in the source files themselves are in `licenses/`. The Xbox package carries all of them, including those of the
libraries from vcpkg, in `LICENSES.txt`.

## Code in this repository

| From | License | Used for |
| --- | --- | --- |
| [OpenNOW-PS5](https://github.com/OpenCloudGaming/OpenNOW-PS5) at `403a630`, by Portablelle, BlackBearReloaded and contributors | GPL-3.0-or-later | Most of `core/src`, including native NVST, `tests/classic_*` and `tests/rtp_layout_test.c` |
| [OpenNOW-Switch](https://github.com/OpenCloudGaming/OpenNOW-Switch), Copyright (c) 2026 OpenCloudGaming | MIT, `licenses/OpenNOW-Switch.txt` | Sign-in, catalog, signaling, WebSocket, SDP and audio packet code, received through OpenNOW-PS5 |
| [OpenNOW](https://github.com/OpenCloudGaming/OpenNOW) for desktop and Android, Copyright (c) 2025 Zortos | MIT, `licenses/OpenNOW-Android.txt`; parts taken from v0.5.5 are GPL-3.0-or-later | Session, input, quality report and haptic formats, received through OpenNOW-PS5. Its Console Mode inspired the interface |
| [libpeer](https://github.com/sepfy/libpeer), Copyright (c) 2021 sepfy | MIT, `licenses/libpeer.txt` | `core/libpeer`, changed for GeForce NOW and Windows |
| [cJSON](https://github.com/DaveGamble/cJSON), Dave Gamble and contributors | MIT, `licenses/cJSON.txt` | `core/src/vendor/cJSON.*` |
| [QR Code generator](https://www.nayuki.io/page/qr-code-generator-library), Project Nayuki | MIT, `licenses/qrcodegen.txt` | `core/src/vendor/qrcodegen.*` |
| [Mozilla CA bundle](https://curl.se/docs/caextract.html), as published by curl | MPL-2.0 | `core/assets/cacert.pem` |
| [moonlight-xbox](https://github.com/TheElixZammuto/moonlight-xbox) | GPL-3.0 | `vcpkg-overlays/ffmpeg`; the frame pool setup in `xbox/video_decoder.cpp` |
| [vcpkg](https://github.com/microsoft/vcpkg), Microsoft | MIT | The port files in `vcpkg-overlays` |

The first commit holds the files from OpenNOW-PS5 unmodified. `git diff efbc5b2 -- core` shows every change since.

## Libraries linked into the app

vcpkg builds these from source, at the versions fixed by `builtin-baseline` in `vcpkg.json` and by `vcpkg-overlays`:
FFmpeg (LGPL-2.1-or-later), curl (curl license), Mbed TLS (Apache-2.0 or GPL-2.0-or-later), libsrtp (BSD-3-Clause),
usrsctp (BSD-3-Clause), Opus (BSD-3-Clause) and zlib (Zlib).

## Not included

Game artwork and titles belong to their publishers. The app loads them from NVIDIA while it runs. GeForce NOW is a
trademark of NVIDIA, Xbox of Microsoft. Neither company is involved in this project.
