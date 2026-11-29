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
- 📱 **AirPlay:** mirror an iPhone, iPad or Mac to the TV, or play your phone's music through it, even during a game.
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
MPEG-2. With any other host, or on Wi-Fi, change *Settings → Quality* as that section says.

### 🔄 Updates

*Settings → Advanced → Check for updates* looks for a newer release, downloads it beside the app and restarts into
it when you choose to. *Automatic updates* looks on every start. It is off unless you turn it on, and the app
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

60 fps needs under 16.7 ms a frame, 30 fps under 33 ms. Measured on the console with a demanding picture: 1080p at
60 fps, small details in every block, all of it moving. The PC's streams are 30 Mbit/s. Decoded as the app decodes
a stream, *Skip deblocking* off, and every picture checked against the same decode on a PC.

| Stream | On the PC | v0.4.1 | v0.5.0 | Change |
|---|---|---:|---:|---:|
| 🏆 **MPEG-2** | Sunshine with `mpeg2_mode = 2` | 9.5 ms | **9.1 ms** | −4% |
| 🪶 **Lean H.264** | Encoder **Software**, preset **ultrafast** | 12.1 ms | **11.3 ms** | −7% |
| H.264, CAVLC | Encoder **Software**, preset *superfast*, *Prefer CAVLC over CABAC* | 24.9 ms | 20.4 ms | −18% |
| H.264, CABAC | Encoder **Software**, preset *superfast* (Sunshine's default) | 34.8 ms | 25.2 ms | −27% |
| 📱 AirPlay | an iPhone's kind of stream: CABAC, about 17 Mbit/s | no AirPlay | 24.7 ms | |

Only the first two fit 60 fps on a picture this busy. The rest fit 30. A calmer picture decodes faster: a real
MPEG-2 stream at 35 Mbit/s took about 7.5 ms a frame. The benchmark is `verbench` (see *Developer tools*).

### Under the hood

- FFmpeg decodes on all six hardware threads.
- Its vector code is patched for the 360's CPU (`patches/ffmpeg-xenon-vmx128.patch`), which lacks the vector
  integer multiplies FFmpeg's own code relies on. MPEG-2's transform is done in vector floats instead, to the same
  pixels.
- Each frame comes as 24 slices, shared between the threads.

## 📱 AirPlay

With the menu open, the console is an AirPlay receiver. On an iPhone, iPad or Mac open *Screen Mirroring* and
choose **Moonlight 360**. **B** on the controller stops it.

> [!WARNING]
> **No 1080p at 60 fps from an iPhone.**
>
> An iPhone mirrors a busy 1080p picture at about 18 Mbit/s, in H.264 with CABAC coding, the heaviest kind for the
> console's CPU. The phone chooses both: the receiver has no setting for either.
>
> With today's FFmpeg decoder a frame of a heavy picture, one full of detail and motion, takes about 25 ms, where
> 60 fps allows 16.7. The picture then stutters and falls behind the phone.
>
> A MacBook sends only about 4 Mbit/s in the same 1080p mode, which the console decodes with time to spare.

*Settings → AirPlay* sets the screen the phone is offered, and 60 or 30 fps:

- **1440** (the default): fewer pixels, so 60 fps mostly holds.
- **1920:** full 1080p. Use it with 30 fps.
- **720:** the lightest.

### 🎵 Music from your phone

Choose **Moonlight 360** as the speaker on the phone (Control Center, the AirPlay button on the music player). Each
new track shows for a few seconds in a corner, with its cover. The music keeps playing during a game, mixed with the
game's sound (*Settings → AirPlay → Music during games*). Mirroring waits until the game ends.

The controller is the phone's remote: **LT** the previous track, **RT** the next, **RS** (the right stick pressed in)
play or pause. In a game they work while the stream menu is open.

On Wi-Fi the music adds many small packets to the game's stream. If it stutters, use a cable or turn *Music during
games* off.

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
- **`tests/`:** the tests that need no console, which CI runs on every pull request. `sh tests/run.sh` (seconds,
  on a PC), `sh tests/decoder.sh` (the console's vector code under QEMU) and `sh tests/stream.sh` (a real Sunshine
  in Docker streaming to the app's stream code).
- **`bench/`:** `decbench`, the console benchmark behind the table above, and `verbench`, an earlier version's
  decoder against the working tree's on the same clips (`dev/scripts/build-verbench.sh`).
- **`vmx_test/`:** checks the 360 vector code against FFmpeg's C code under QEMU, with no console.
- **`menu_preview/`:** renders the menus to PNG on a PC. The screenshots come from it.
- **`make_clips.sh`, `make_detail_clips.sh`:** make the benchmarks' test clips.

## 🤝 Contributing

Fixes and features are welcome. [CONTRIBUTING.md](CONTRIBUTING.md) says what a change needs: the tests passing, a
test with every fix, and a word on what was run on a console.

## 🙏 Credits and license

Built on [moonlight-common-c](https://github.com/moonlight-stream/moonlight-common-c),
[moonlight-tv](https://github.com/mariotaku/moonlight-tv)'s libgamestream, [xsdk](https://github.com/xenosworks/xsdk),
FFmpeg, Opus, mbedTLS, curl and expat. AirPlay is [UxPlay](https://github.com/FDH2/UxPlay)'s receiver library, with
[libplist](https://github.com/libimobiledevice/libplist) and [Monocypher](https://monocypher.org).
[Free60](https://free60.org) documented the hardware.

GPLv3 (see [LICENSE](LICENSE)); the submodules keep their own licenses. Not affiliated with Microsoft or Moonlight.
Xbox 360 is a trademark of Microsoft.

## 💙💛 A note from Ukraine

My country is fighting for its right to exist, and it needs help. If you like this project, please consider
supporting its defense:

- [Come Back Alive](https://savelife.in.ua/en/donate-en/), a foundation helping its defenders since 2014
- [UNITED24](https://u24.gov.ua/), the official fundraising platform

Thank you.
