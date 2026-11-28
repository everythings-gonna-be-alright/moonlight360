#!/bin/sh
# Makes verbench's clips in dev/bench/data: 90 frames of 1080p60 with small details in every block that move
# together (a Mandelbrot under a pattern of 3-pixel cells and a little grain, zooming in and turning), unlike
# make_clips.sh's noise, which no motion vector follows. One picture, encoded as each sender does:
#   detail_airplay    a phone's mirroring: Apple's encoder, High profile, CABAC, one slice a frame, 16 Mbit/s or so
#   detail_x264_lean  Sunshine's software encoder at "ultrafast": CAVLC, no deblocking, whole-pixel motion
#   detail_x264_cavlc the same at "superfast" with Prefer CAVLC on: sub-pixel motion and deblocking
#   detail_x264_cabac the same as Sunshine sets it by default: superfast, CABAC
#   detail_mpeg2      Sunshine's MPEG-2 (mpeg2_mode = 2): a slice a macroblock row
# The PC streams are 30 Mbit/s at 60 fps in 24 slices, P frames only. Then decodes each on this machine as the app
# does and writes the pictures' checksums to dev/bench/data/detail_sums.h, for verbench to compare the console's
# with. Needs ffmpeg, x264 and build/vmx_test/decode_check_pc (dev/vmx_test/decode.sh builds it).
set -e
cd "$(dirname "$0")/.."
mkdir -p dev/bench/data build
STILL=build/detail_still.png
SRC=build/detail_source.y4m
FRAMES=90
if [ ! -f "$SRC" ]; then
    # The still, larger than the screen: the fractal's colours over a rule 110 cellular pattern, its cells 3 pixels.
    ffmpeg -v error -y -f lavfi -i "mandelbrot=s=2880x1620:r=1:start_scale=0.012:end_scale=0.012:start_x=-0.743643887037158704752191506114774:start_y=-0.131825904205311970493132056385139:maxiter=1200:inner=mincol" \
        -f lavfi -i "cellauto=s=960x540:rule=110:full=1:random_seed=360:random_fill_ratio=0.5:r=1" \
        -filter_complex "[1:v]scale=2880:1620:flags=neighbor,format=gbrp[c];[0:v]format=gbrp[m];[m][c]blend=all_mode=overlay:all_opacity=0.55,noise=alls=10:allf=u:all_seed=360,format=yuv420p" \
        -frames:v 1 "$STILL"
    # In motion: a slow zoom in and a turn that swings, so blocks move by different amounts, most by part of a pixel.
    ffmpeg -v error -y -loop 1 -framerate 60 -i "$STILL" \
        -vf "zoompan=z='1+0.0012*on':x='iw/2-(iw/zoom/2)':y='ih/2-(ih/zoom/2)':d=1:s=2400x1350:fps=60,rotate=a='0.10*sin(2*PI*t/2.5)':ow=1920:oh=1080:bilinear=1,format=yuv420p" \
        -frames:v $FRAMES -f yuv4mpegpipe "$SRC"
fi
x264clip() {   # name, encoder settings
    # shellcheck disable=SC2086
    x264 --quiet --no-progress $2 --tune zerolatency --bframes 0 --ref 1 --slices 24 --threads 1 \
        --bitrate 30000 --vbv-maxrate 30000 --vbv-bufsize 500 --keyint infinite --no-scenecut --fps 60 \
        -o "dev/bench/data/$1.h264" "$SRC"
}
x264clip detail_x264_lean "--preset ultrafast"
x264clip detail_x264_cavlc "--preset superfast --no-cabac"
x264clip detail_x264_cabac "--preset superfast"
ffmpeg -v error -y -i "$SRC" -c:v mpeg2video -profile:v main -bf 0 -g 600 -keyint_min 1 -sc_threshold 1000000000 \
    -flags +cgop+low_delay -b:v 30000k -minrate 30000k -maxrate 30000k -bufsize 30000k -threads 6 -thread_type slice \
    -f mpeg2video dev/bench/data/detail_mpeg2.m2v
# A phone's stream: Apple's own encoder where there is one, else x264 shaped like it.
if ffmpeg -hide_banner -encoders 2>/dev/null | grep -q h264_videotoolbox; then
    ffmpeg -v error -y -r 60 -i "$SRC" -c:v h264_videotoolbox -profile:v high -b:v 20M -bf 0 -g 600 -realtime 1 \
        -r 60 -f h264 dev/bench/data/detail_airplay.h264
else
    x264 --quiet --no-progress --preset veryfast --profile high --tune zerolatency --bframes 0 --ref 1 --slices 1 \
        --threads 1 --bitrate 16000 --vbv-maxrate 16000 --vbv-bufsize 16000 --keyint infinite --no-scenecut --fps 60 \
        -o dev/bench/data/detail_airplay.h264 "$SRC"
fi

# The pictures' checksums, decoded here the way the app decodes each: six slice threads taking 24 slices from a
# queue with edges between slices left unfiltered (AV_CODEC_FLAG2_FAST), or six frame threads for the phone's.
CHECK=build/vmx_test/decode_check_pc
[ -x "$CHECK" ] || { echo "no $CHECK: run dev/vmx_test/decode.sh once to build it"; exit 1; }
{
    echo "/* Made by dev/make_detail_clips.sh: each clip's frames and the checksum of its pictures decoded on the PC. */"
    for clip in airplay x264_lean x264_cavlc x264_cabac mpeg2; do
        file=dev/bench/data/detail_$clip.h264
        [ $clip = mpeg2 ] && file=dev/bench/data/detail_mpeg2.m2v
        if [ $clip = airplay ]; then out=$(FAST=1 FRAME_THREADS=1 "$CHECK" "$file" 6 0)
        else out=$(FAST=1 SLICES=24 "$CHECK" "$file" 6 0); fi
        frames=${out%% frames*}
        sum=${out##*checksum }
        echo "#define SUM_$(echo $clip | tr a-z A-Z) 0x$sum   /* $frames frames, $(($(wc -c < "$file") / 1000)) KB */"
    done
} > dev/bench/data/detail_sums.h
cat dev/bench/data/detail_sums.h
ls -la dev/bench/data/detail_*
