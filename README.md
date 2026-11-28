# 🌙 Moonlight 360

[![Stand With Ukraine](https://raw.githubusercontent.com/vshymanskyy/StandWithUkraine/main/badges/StandWithUkraine.svg)](https://stand-with-ukraine.pp.ua)
[![Release](https://img.shields.io/github/v/release/everythings-gonna-be-alright/moonlight360?include_prereleases&label=release)](https://github.com/everythings-gonna-be-alright/moonlight360/releases)
[![Downloads](https://img.shields.io/github/downloads/everythings-gonna-be-alright/moonlight360/total)](https://github.com/everythings-gonna-be-alright/moonlight360/releases)
[![License: GPL v3](https://img.shields.io/badge/license-GPLv3-blue)](LICENSE)
![Platform: Xbox 360 RGH/JTAG](https://img.shields.io/badge/platform-Xbox%20360%20RGH%2FJTAG-107C10)

**Stream your PC games to an Xbox 360.** 🎮 Yes, the 2005 one. Up to **1080p at 60 fps**.

An unofficial [Moonlight](https://moonlight-stream.org) client for RGH/JTAG consoles. It works with
[Sunshine](https://github.com/LizardByte/Sunshine) and its forks (Apollo, Vibeshine), and is built with the
open-source [xsdk](https://github.com/xenosworks/xsdk): no Microsoft XDK involved.

![A tour of the menus](docs/screenshots/v0.4/tour.webp)

## ✨ Features

- 🏆 **MPEG-2 streaming:** the format the Xbox 360 decodes best. 1080p at 60 fps with the best performance and
  picture. H.264 too.
- 📺 **True 1080p60** on a 1080p TV, not 720p scaled up.
- 📱 **AirPlay:** mirror an iPhone, iPad or Mac to the TV.
- ⚡ **Low latency:** about 40 ms from PC to TV, and an estimate for the settings you pick.
- 🖱️ **Mouse and keyboard** from the controller, for the PC's desktop and launchers.
- 🔎 **Finds your PC** on the network, wakes it (Wake-on-LAN), shows game covers and your recent games.
- 📊 **Stats HUD:** frame rate, latency, packet loss, CPU and GPU load.
- 🔄 **Updates itself** from GitHub releases, if you turn that on.

Not supported: HEVC, AV1 and HDR. The console is older than all three.

## 🚀 Quick start

You need an RGH/JTAG console with a homebrew dashboard (Aurora, FreeStyle Dash or XeXMenu), and a PC running
Sunshine, Apollo or Vibeshine on the same network.

1. **Download** `moonlight360.xex` from
   [Releases](https://github.com/everythings-gonna-be-alright/moonlight360/releases).
2. **Copy** it to a folder on the console, for example `Hdd1:\Apps\Moonlight360\` (FTP or a FAT32 USB stick), and
   launch it.
3. **Find the PC.** On *Play*, press **A** on *Find your PC* and choose it, or type its IP address.
4. **Pair, once.** Pick *Start streaming* and type the 4-digit PIN from the console into the host's web UI
   (`https://localhost:47990` → *PIN*).
5. **Play.** Hold **Back** for a second to open the stream menu (another button or combination can be set in
   *Settings → Controls → Stream menu*).

Settings are saved to `moonlight.ini` next to the `.xex`. If something goes wrong, `moonlight360.log` says why.

A new install starts at **MPEG-2 · 1080p · 60 fps · 35 Mbps**, the recommended setting below. It needs a host with
MPEG-2; with any other, or on Wi-Fi, change *Settings → Quality* as that section says.

### 📱 AirPlay

While the menu is open, the console is an AirPlay receiver: on an iPhone, iPad or Mac open *Screen Mirroring* and
choose **Moonlight 360**. **B** on the controller stops it. *Settings → AirPlay* turns it off, renames it, and
sets the screen offered: **1440** (the default: a phone at full height, smooth at 60 fps), **1920** (the sharpest
landscape, and right for a Mac; pick 30 fps with it) or **720**.

### 🔄 Updates

*Settings → Advanced → Check for updates* looks for a newer release, downloads it beside the app and restarts into
it when you choose to. *Automatic updates* looks on every start; it is off unless you turn it on, and the app
offers it once. A download is taken only from this repository's releases, over HTTPS with GitHub's certificate
checked, and only if it matches the release's SHA-256. The console's date has to be right for that check.

## ⚡ Best settings and performance

> [!NOTE]
> **A network cable is best.** Over the console's Wi-Fi the stream no longer freezes in normal play, but in rare
> cases it still can: the console then receives nothing until it's rebooted. On a cable it's solid. On Wi-Fi keep
> the bitrate at 25 Mbit/s or less, about what the console's Wi-Fi carries.

### Recommended for 1080p: MPEG-2 🏆

**1080p · 60 fps with the MPEG-2 codec: the best performance and image quality.** MPEG-2 is far lighter for the
console to decode than H.264, so nothing has to be left out to keep up.

- **On the PC:** a recent Sunshine, with MPEG-2 on (`mpeg2_mode = 2` in its configuration).
- **On the console:** *Settings* → *Quality*: **1920×1080**, **60 fps**, *Video codec* → **MPEG-2**.
- **On Wi-Fi** keep the bitrate at 25 Mbit/s or less.

### With H.264: a lean stream 🪶

For a host without MPEG-2: **1080p · 60 fps · 30 Mbit/s.** The PC's processor encodes a stream that is half the
console's decoding work. Measured: 59 fps, 40 ms from PC to screen.

- **On the PC** (the host's web UI): *Force a Specific Encoder* → **Software**, *SW Presets* → **ultrafast**.
- **On the console:** 1920×1080, 60 fps, *Skip deblocking* off. The stats HUD shows `CAVLC lean` when it works.
- **The cost of the speed:** the picture is a little blockier, and fast motion can turn noisy.

### No spare CPU on the PC?

Keep the hardware encoder, with *Prefer CAVLC over CABAC* on:

- 720p or 1600×900 at 60 fps
- 1080p at 30 fps, with *Skip deblocking* on

### Decode time per 1080p frame

60 fps needs under 16.7 ms a frame, 30 fps under 33 ms.

| Stream | On the PC | *Skip deblocking* | at 30 fps | at 60 fps |
|---|---|---|---:|---:|
| 🏆 **MPEG-2** | Sunshine with `mpeg2_mode = 2` | not in this codec | 10 ms | **7 ms** |
| 🪶 **Lean** | Encoder **Software**, preset **ultrafast** | off | 17 ms | **12 ms** |
| Hardware encoder | *Prefer CAVLC over CABAC* | on | 20 ms | 15 ms |
| Hardware encoder | *Prefer CAVLC over CABAC* | off | 30 ms | 23 ms |

### Under the hood

- FFmpeg decodes on all six hardware threads.
- Its vector code is patched for the 360's CPU (`patches/ffmpeg-xenon-vmx128.patch`), which lacks the vector
  integer multiplies FFmpeg's own code relies on. MPEG-2's transform is done in vector floats instead, to the same
  pixels.
- Each frame comes as 24 slices, shared between the threads.

## 🛠️ Building

Everything builds in Docker, on Linux or macOS.

```sh
git clone --recursive https://github.com/everythings-gonna-be-alright/moonlight360.git && cd moonlight360
docker build -t moonlight-xsdk-toolchain -f docker/xsdk-toolchain.dockerfile third_party/xsdk/tools/toolchain  # ~10 min, once

run() { docker run --rm -v "$PWD":/work moonlight-xsdk-toolchain /work/$1; }
run scripts/build-xsdk.sh
run scripts/build-ffmpeg.sh
run scripts/build-app.sh      # -> build/app/dist/moonlight360.xex
```

## 🧰 Developer tools (`dev/`)

Not needed to build or use the app.

- **`devlaunch` + `devserver.py`:** send builds to the console over the network and get the logs back.
- **`bench/`:** `decbench`, the console benchmark behind the table above, and `verbench`, an earlier version's
  decoder against the working tree's on the same clips (`dev/scripts/build-verbench.sh`).
- **`vmx_test/`:** checks the 360 vector code against FFmpeg's C code under QEMU, with no console.
- **`menu_preview/`:** renders the menus to PNG on a PC. The screenshots come from it.
- **`make_clips.sh`, `make_detail_clips.sh`:** make the benchmarks' test clips.

## 🙏 Credits and license

Built on [moonlight-common-c](https://github.com/moonlight-stream/moonlight-common-c),
[moonlight-tv](https://github.com/mariotaku/moonlight-tv)'s libgamestream, [xsdk](https://github.com/xenosworks/xsdk),
FFmpeg, Opus, mbedTLS, curl and expat. [Free60](https://free60.org) documented the hardware.

GPLv3 (see [LICENSE](LICENSE)); the submodules keep their own licenses. Not affiliated with Microsoft or Moonlight.
Xbox 360 is a trademark of Microsoft.

## 💙💛 A note from Ukraine

My country is fighting for its right to exist, and it needs help. If you like this project, please consider
supporting its defense:

- [Come Back Alive](https://savelife.in.ua/en/donate-en/), a foundation helping its defenders since 2014
- [UNITED24](https://u24.gov.ua/), the official fundraising platform

Thank you.
