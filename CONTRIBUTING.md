# Contributing to Moonlight 360

Fixes, features and reports are welcome. This page says what a change needs before it can go in.

## Before you start

- **Open an issue first** for anything bigger than a fix, so nobody builds what won't be merged.
- **A bug report** should have the app's version, the host (Sunshine, Apollo, Vibeshine and its version), cable or
  Wi-Fi, and `moonlight360.log` (*Settings → Advanced → Logging*).
- **No Microsoft code.** The app is built with the open-source [xsdk](https://github.com/xenosworks/xsdk). Nothing
  from the XDK, leaked or not, can come in.
- **Licence:** GPLv3. What you send is under it. Third-party code needs a licence that fits it.

## Building and running

The README's *Building* section builds the app in Docker. `dev/` has the tools for a console on your network:
`devlaunch` and `devserver.py` send a build and bring its log back.

## What every change needs

1. **The tests pass:** `sh tests/run.sh`. It runs on a PC in seconds, with no console and no Docker. A change to the
   decoder also needs `sh tests/decoder.sh`, which runs the console's vector code under QEMU, and a change to
   streaming `sh tests/stream.sh`, which streams from a real Sunshine in Docker to the app's stream code on a PC
   playing the console (`tests/pc/console.c`). Both need Docker and take minutes. On a pull request CI runs
   `tests/run.sh` by itself, and the other two once the maintainer approves the run.
2. **A fix comes with a test that fails without it,** wherever the code can run on a PC. Keep logic apart from the
   console so that it can: `stream/rumble.c` and `core/release.c` take their clock, pad and input as arguments, and
   `stream/input.c` and `core/update.c` only connect them to the console.
3. **Say what you ran, and where.** "Tested on a console (cable, Sunshine 2025.x)", or "not run on a console". An
   honest "not tested" is fine. A guess written as a fact is not.

## By the part you change

- **The decoder** (`patches/ffmpeg-xenon-vmx128.patch`): the picture must stay bit for bit the same.
  `sh dev/vmx_test/decode.sh <clips>` has to end in `PASS`. Give times from a console, before and after:
  `verbench` compares two versions on the same clips (`dev/scripts/build-verbench.sh`).
- **Menus and the overlay:** look at them with `sh dev/menu_preview/build.sh` and attach the pictures, in English
  and in the other languages (`PREVIEW_LANG=uk`, `fr` or `es`). What the buttons do goes in `tests/test_menu.c`.
  Text the user reads goes through `T("...")`, with its translations in `app/lang/strings.json`
  (`python3 dev/lang/gen.py` lists what is missing).
- **A new setting** needs a default, its line read and written in `core/config.c`, a row with help text, its
  translations, and a place in `tests/test_config.c`.
- **Third-party code** (`third_party/`): never changed in place alone. Every change is a file in `patches/` that a
  build script applies, and the patch must equal the submodule's diff. A change left only in your checkout
  disappears from everyone else's build without a word.
- **The updater** (`core/update.c`): it runs what it downloads. The certificate check, the pinned repository and
  the SHA-256 check stay. Report a weakness there to the maintainer privately, not in a public issue.
- **Anything on the network during a stream:** the console's Wi-Fi adapter stops receiving until a reboot under
  some loads (many small packets a second, rumble commands). Read the notes in `app/src/main.c` and
  `core/config.c` before adding traffic, and test on Wi-Fi if you can.

## Code

- C17, four spaces, lines up to 120 columns.
- **Comments say why,** and where a number comes from a measurement, they say when and on what. The code already
  says what.
- No commented-out code, no switches nothing uses. A test switch is marked `TEST` and says how to turn it on.
- A warning the compiler gives is fixed, not silenced.

## Words the user reads

Menus, the README, the changelog and release notes:

- Plain words and short sentences. Say what the user can do about it.
- No semicolons. Two sentences read better.
- A claim about speed or quality comes with the number behind it.

## Commits and pull requests

- One change a commit. The subject says what changed, the body why and how it was checked.
- A pull request says what it changes for the user, what was tested and on what, and what wasn't.
- Releases are cut by the maintainer: the version in `app/src/core/version.h` and `app/CMakeLists.txt`, the lines
  of *What's new* there, and `CHANGELOG.md`.

## Help from an AI

Welcome, and much of this project was written with one. You answer for what you send all the same: you have read
it, you understand it, and you have run it.
