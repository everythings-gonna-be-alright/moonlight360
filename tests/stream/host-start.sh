#!/bin/sh
# Starts the test host: the screen, the sound, a moving picture on the screen, then Sunshine (in the foreground).
set -e
export DISPLAY=:0 XDG_RUNTIME_DIR=/tmp/runtime
mkdir -p "$XDG_RUNTIME_DIR" ~/.config/sunshine
Xvfb :0 -screen 0 1920x1080x24 -nolisten tcp >/tmp/xvfb.log 2>&1 &
pulseaudio --daemonize=yes --exit-idle-time=-1 --load=module-null-sink >/tmp/pulse.log 2>&1 || true
sleep 1
# Something that moves, so every frame is a new picture to encode and decode.
ffplay -loglevel error -nostats -fs -an -f lavfi -i "testsrc2=size=1920x1080:rate=60" >/tmp/ffplay.log 2>&1 &
cat > ~/.config/sunshine/sunshine.conf <<CONF
sunshine_name = moonlight360-test
capture = x11
encoder = software
sw_preset = ultrafast
mpeg2_mode = 2
origin_web_ui_allowed = wan
min_log_level = info
CONF
sunshine --creds test test >/dev/null 2>&1
exec sunshine ~/.config/sunshine/sunshine.conf
