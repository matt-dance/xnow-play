## Summary

<!-- Describe what this change does and why. Keep pull requests focused on one subject. -->

## Testing

- [ ] Built and ran `ctest` locally (or verified CI `core-tests` and `xbox` jobs)
- [ ] Tested on console (if applicable — specify Xbox Series S / Series X and TV mode)
- [ ] Checked `screens-<run>` CI screenshots (if UI changed)
- [ ] Ran with ASan/UBSan/TSan (if threads, locks, or buffers changed)

## Safety & license checklist

- [ ] No tokens, session IDs, network addresses, or response bodies are written to logs
- [ ] Does not terminate cloud sessions that XNOW Play did not start
- [ ] Keeps DTLS certificate fingerprint verification intact
- [ ] New source files include `SPDX-License-Identifier: GPL-3.0-or-later` and any third-party code is listed in `THIRD_PARTY_NOTICES.md`
