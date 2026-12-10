# Contributing to Heart Link

Thanks for helping. Bug reports, fixes, new screens and ports to other boards are all welcome.

## Before you start

- For anything bigger than a small fix, open an issue first so we can agree on the approach.
- Security problems: see [SECURITY.md](SECURITY.md), not a public issue.
- Read [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) for how devices, radio, server and protocol fit together.

## Building

Set up the Arduino IDE as in the [README](README.md#setting-up-the-arduino-ide-one-time) and open
`heart_link_amoled/heart_link_amoled.ino`. Without a `heartlink_server.h` the sketch still compiles; devices can then
only be set up over USB. To build with invite codes against your own server, run `setup-server.ps1`, or copy
[`heartlink_server.example.h`](heart_link_amoled/heartlink_server.example.h) to `heartlink_server.h` and fill it in.

You can check screen changes without a board:

```sh
tools/preview/preview.sh heart_link_amoled/heart_link_amoled.ino 0 1 2
```

(needs `g++`, `curl`, and Python 3 with Pillow). See [Previewing the screens](README.md#previewing-the-screens-without-the-board).

## Things that bite

- **Function prototypes.** The Arduino IDE inserts a prototype for every function above the *first* function in the
  `.ino`. So no function may be defined before the structs and enums its signature uses; keep new types in the
  `LINK TYPES` section near the top.
- **Firmware version.** Raise `FW_VERSION_TEXT` for any firmware change that will be pushed as a remote update; a
  device only installs a file whose marker matches the version it was offered.
- **The screen font** (`smooth_fonts.h`) is generated: change `tools/fonts/make_fonts.py` and re-run it, don't edit
  the header.
- **Protocol changes** must stay compatible with devices already in the field, or bump the topic version and say so
  in the PR.

## Pull requests

- Keep each PR to one change, and describe what a tester should see on the device.
- If the firmware changed, say which board(s) you flashed and tested on, and add a short device check list.
- Never commit `heartlink_server.h`, `secrets.h`, keys, certificates, Wi-Fi passwords, real host names or personal
  paths. Use placeholders like `yourname.duckdns.org` and `192.168.1.20`.
- By contributing you agree that your contribution is licensed under the project's [MIT License](LICENSE).

## Code of conduct

Be kind and assume good faith. Harassment or personal attacks aren't welcome here; the maintainer may remove
comments or block accounts that cross that line. This project follows the spirit of the
[Contributor Covenant](https://www.contributor-covenant.org/version/2/1/code_of_conduct/).
