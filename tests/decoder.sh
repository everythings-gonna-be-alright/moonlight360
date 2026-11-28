#!/bin/sh
# The decoder as the console runs it, with no console: FFmpeg with the project's patch built for PowerPC with the
# vector unit, run under QEMU, must decode every frame to the same pixels as FFmpeg's plain C on this machine
# (dev/vmx_test/decode.sh does the building and comparing). On short clips made here, shaped as each sender's:
# Sunshine's H.264 (CAVLC and CABAC, 24 slices, with deblocking and without), MPEG-2 (a slice a row), and a
# phone's AirPlay stream (CABAC, one slice a frame), that one also with frame threads as AirPlay decodes.
#   sh tests/decoder.sh            Needs Docker, ffmpeg and x264. About 10 minutes the first time, then 2.
# QEMU's PowerPC isn't the console's: its vector unit has instructions Xenon lacks. scripts/build-ffmpeg.sh fails
# if any are used, so the build for the console is the check for that, and this one is for the pixels.
set -eu
cd "$(dirname "$0")/.."
OUT=build/tests/clips
mkdir -p "$OUT"
SRC=$OUT/source.y4m
FRAMES=12
# 1080p with detail in every block, moving: a zooming fractal under grain (dev/make_clips.sh's picture, shorter).
[ -f "$SRC" ] || ffmpeg -v error -f lavfi \
    -i "mandelbrot=s=1920x1080:r=60:start_scale=3:end_scale=1.5,noise=alls=10:allf=t+u:all_seed=360,format=yuv420p" \
    -frames:v $FRAMES -f yuv4mpegpipe -y "$SRC"
clip() {   # name, x264 settings
    [ -f "$OUT/$1.h264" ] && return
    # shellcheck disable=SC2086
    x264 --quiet --no-progress $2 --tune zerolatency --bframes 0 --ref 1 --threads 1 --bitrate 20000 \
        --vbv-maxrate 20000 --vbv-bufsize 400 --keyint infinite --no-scenecut --fps 60 -o "$OUT/$1.h264" "$SRC"
}
clip sunshine_cavlc "--preset superfast --no-cabac --slices 24"
clip sunshine_cabac "--preset superfast --slices 24"
clip sunshine_lean "--preset ultrafast --slices 24"
clip airplay_cabac "--preset veryfast --profile high --slices 1"
[ -f "$OUT/sunshine_mpeg2.m2v" ] || ffmpeg -v error -i "$SRC" -c:v mpeg2video -profile:v main -bf 0 -g 600 -sc_threshold 1000000000 \
    -flags +cgop+low_delay -b:v 20000k -minrate 20000k -maxrate 20000k -bufsize 20000k -threads 6 \
    -thread_type slice -f mpeg2video -y "$OUT/sunshine_mpeg2.m2v"

echo "slice threads, as a PC's stream is decoded"
sh dev/vmx_test/decode.sh "$OUT/sunshine_cavlc.h264" "$OUT/sunshine_cabac.h264" "$OUT/sunshine_lean.h264" \
    "$OUT/sunshine_mpeg2.m2v" "$OUT/airplay_cabac.h264"
echo "frame threads, as AirPlay is decoded (v0.4.1's vector code got this picture wrong)"
FRAME_THREADS=1 sh dev/vmx_test/decode.sh "$OUT/airplay_cabac.h264"
