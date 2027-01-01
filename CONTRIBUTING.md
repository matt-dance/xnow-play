# Contributing to XNOW Play

Thank you for helping. Reports from consoles and TVs other than an Xbox Series S are especially useful. All
participants are expected to follow the [Code of Conduct](CODE_OF_CONDUCT.md).

## Reporting a problem

Open an issue with the release version or build number, console model, TV refresh rate and whether VRR/HDR is on, what
you did, what happened, and the end of `xnow.log`. The README explains where to find it. **Never attach `account.bin`
or `session.bin`**: they hold your NVIDIA login.

## Changing the code

1. Build the core and run the tests on macOS or Linux, as the README shows. No Windows machine is needed: GitHub Actions
   builds the Xbox package for every push, including on your fork once you turn on Actions there.
2. Read the [development guide](docs/DEVELOPMENT.md), above all "Rules this code follows".
3. Keep a pull request to one subject, say how you tested it, and name the console if you tried it on one.
4. After changing the interface, look at the drawn screens in the `screens-<n>` download of your build.
5. After changing threads or buffers, run the tests with `-fsanitize=address,undefined` and `-fsanitize=thread`.

Rules that protect users:

- Never write tokens, session IDs, network addresses or response bodies to the log.
- Never end a cloud session that XNOW Play did not start itself.
- Keep the check of the server's DTLS certificate fingerprint.

Fixes to code that came from OpenNOW are often useful there too. Please consider offering them to that project. Do not
ask the OpenNOW authors for help with XNOW Play.

## License

Your contribution is licensed under GPL-3.0-or-later. New source files start with
`// SPDX-License-Identifier: GPL-3.0-or-later`. If you bring in code from elsewhere, its license must allow this, and it
belongs in `THIRD_PARTY_NOTICES.md`.
