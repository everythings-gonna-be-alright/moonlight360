# Changelog

## v0.6.0

- **Music from your phone over AirPlay:** choose *Moonlight 360* as the speaker on an iPhone. Each new track shows for a few seconds in a corner, with its cover, title, artist and where it is in the track. The music keeps playing during a game, mixed with the game's sound (*Settings → AirPlay → Music during games*, on unless you turn it off). A phone that tries to mirror during a game is turned away. *Track popups in games* hides the track card while you play.
- **The controller as the phone's remote:** **LT** the previous track, **RT** the next, **RS** (the right stick pressed in) play or pause. Over the menu at any time, and in a game while the stream menu is open, where the track card stays up.
- **Smoother AirPlay mirroring:** up to 8 frames wait for the decoder instead of 2, so a short heavy moment no longer makes the phone drop frames. If the decoder stays behind, the wait goes back to 2 frames for a while, so the delay can't grow.
- **Saved PCs:** switch between your PCs from *Your PCs* (**X** on *Play*, or *Settings → PC → Host PC*). Each keeps its own game, recent games and Wake-on-LAN address. *Forget this PC* moves on to the next saved one.
- **The menus in Ukrainian, French and Spanish:** *Settings → Look → Language*. *Auto* follows the console's language (French and Spanish, English for any other). Messages from the PC, such as its app names, stay as the PC writes them.
- **One look:** the Classic look and the *Look* setting are gone. Moonlight now has only the menus it opens with (Play, Settings, About).
- **Closing the game from the stream menu** takes **A** held for half a second, not a whole second.
- **All apps:** after you choose a game there, the cursor is on *Start streaming*, not back on *All apps*.
- **Smoother menus:** in *Settings* the highlight slides from row to row. On *Play* and in *All apps* the cover or button under the cursor eases up and back. Leaving a stream dims the game's last picture behind a card that says what's happening, and the menu fades in.
- **What's new** has a new look: each change with its own headline.
- *Skip deblocking* is greyed out while the codec is MPEG-2, which has no deblocking filter. In the language list, Ukrainian comes last.
- **Vibration that got stuck now stops.** A controller sometimes kept vibrating after the game had stopped asking for it. Rumble now stops when the stream menu opens and when the stream ends, and a controller the PC has said nothing to for 10 seconds is stopped. A command the console refuses is sent again, up to three times, where it used to be lost.

## v0.5.0

- **AirPlay:** mirror an iPhone, iPad or Mac to the TV while the menu is open. On the device choose *Screen Mirroring* → *Moonlight 360*. *Settings → AirPlay* has its name, the screen size offered (1440, 1920 or 720), 60 or 30 fps and a sound delay. 1920 at 60 fps warns that a busy picture stutters.
- **H.264 decodes faster,** to the same picture. On a 1080p60 test stream of small moving details at 30 Mbit/s, a frame takes:

  | Stream | v0.4.1 | v0.5.0 | |
  |---|---:|---:|---:|
  | x264 *superfast*, CABAC (Sunshine's default) | 34.8 ms | 25.2 ms | −27% |
  | x264 *superfast*, *Prefer CAVLC* | 24.9 ms | 20.4 ms | −18% |
  | x264 *ultrafast* (lean) | 12.1 ms | 11.3 ms | −7% |
  | MPEG-2 | 9.5 ms | 9.1 ms | −4% |

  Most of it is the deblocking filter, now done a macroblock at a time in vector code, and slices handed to the threads largest first.
- **New installs start at MPEG-2 · 1080p · 60 fps · 35 Mbps,** the best picture the console keeps up with. It needs Sunshine with `mpeg2_mode = 2`. On the console's Wi-Fi lower the bitrate to 25 Mbps. Settings you already have stay as they are.
- **Updates from inside the app:** *Settings → Advanced → Check for updates* looks on GitHub for a newer version, downloads it and restarts into it when you say so. *Automatic updates* does the looking on every start. It is off unless you turn it on. The download comes over HTTPS with GitHub's certificate checked, and must match the release's SHA-256.
- **What's new:** shown once, the first time a new version starts.

## v0.4.1

- **MPEG-2 decodes about 30% faster,** to the same picture: its block copies and its transform now run in vector code written for the console's processor. A 1080p frame of the heaviest test clip takes 10.0 ms, down from 15.1.

## v0.4.0

- **A new look, Fresh,** the default: covers first, sections in Settings, a centred stream menu, a short startup animation. The old look stays as Classic (*Settings → Look*).
- **Latency estimate** in *Settings → Quality*: PC to TV for the settings chosen, and whether decoding keeps up.
- **Forget this PC** (*Settings → PC*, hold A).
- **MPEG-2 is the recommended codec for 1080p:** the best the console does, in performance and picture.
- **Wi-Fi:** two freeze triggers avoided (rumble, short audio packets), but a stream can still freeze. Use a cable.
- **Bitrate up to 70 Mbps.** *Fast decode* is now *Skip deblocking*.
- **Stats:** the frame's quantiser (QP) in the detailed view.
- **Faster decoding:** the frame's planes laid out to suit the CPU's cache.

## v0.3.0

- **New look:** Ubuntu Sans font, smooth Material icons, animated moon, motion, optional menu sounds.
- **Night sky:** rare events on the Play tab, minutes apart: birds, a comet, a meteor shower, a blood moon, a UFO, fireflies, a constellation, a plane, an aurora.
- **True 1080p picture:** 1920×1080 on a 1080p TV, 720p on any other; automatic.
- **Mouse and keyboard from the controller:** mouse mode, on-screen keyboard typing, Esc, Alt + Tab and other keys (stream menu: **X** mouse, **Y** type).
- **Bitrate up to 50 Mbps** (was 30), with a warning past 40 Mbps at 1080p60.
- **Themes:** Orange, Blue, Violet, Pink.
- **Find your PC:** scans the network; no typing IP addresses.
- **Covers:** app picker with box art; Recent row on the Play tab (A stream, Y choose, X remove).
- **Connecting:** step-by-step progress; plain-language errors with Try again. Start streaming answers the press with a short animation.
- **New settings:** Wake the PC (Wake-on-LAN), Reconnect on start, Rumble, Recent apps, Stats position and size.
- **MPEG-2 (beta)** codec option (Sunshine with `mpeg2_mode = 2`) and Slices per frame.
- **Stream menu:** hold Back (was Back + Start).
- **Logging** off by default; timestamped; viewable in About.
- **Settings** grouped into sections; About tab with credits.
- **Faster menus and HUD:** shapes and text drawn in batches.
- **Defaults:** 720p60, low-latency display on, fast decode off.
- Controllers polled 500×/s (was 1000).
- Removed: GPU decoding (beta).

## v0.2.0

- **Stats HUD:** compact or detailed; latency by stage, ping, loss, CPU/GPU load, graphs.
- **Low-latency display** option.
- Controllers polled ~1000×/s.

## v0.1.0

- First release: pairing, app list, H.264 up to 1080p30, Opus stereo, controllers 1–4 with rumble.
