#!/bin/sh
# A real stream with no console: Sunshine in one container (tests/stream/host.dockerfile: a virtual screen, its
# software encoder), the app's stream code in another, on a PC playing the console (tests/pc/console.c). Pairs,
# launches, decodes, plays the sound, sends the controller, ends the stream, and streams again paired already.
#   sh tests/stream.sh [seconds]       Needs Docker. About 10 minutes the first time (FFmpeg and the libraries are
#                                      built in the client), then 1.
# Streams MPEG-2 at 1080p (a new install's preset) and H.264 at 720p. What it doesn't reach: the console's own
# network, its GPU and its CPU's speed.
set -eu
cd "$(dirname "$0")/.."
SECONDS_OF_VIDEO=${1:-15}
NET=moonlight360-test
HOST=moonlight360-test-host
docker build -q -t moonlight360-test-host -f tests/stream/host.dockerfile tests/stream >/dev/null
docker build -q -t moonlight360-test-client -f tests/stream/client.dockerfile tests/stream >/dev/null
# The project's patches, as scripts/build-app.sh and build-ffmpeg.sh apply them (each once).
apply_patch() {   # checkout, patch
    git -C "$1" apply --reverse --check "$PWD/$2" 2>/dev/null || git -C "$1" apply "$PWD/$2"
}
apply_patch third_party/ffmpeg patches/ffmpeg-xenon-vmx128.patch
for p in mbedtls3-cbc-padding sdp-options legacy-codecs; do
    apply_patch third_party/moonlight-tv/core/moonlight-common-c patches/moonlight-common-c-$p.patch
done
docker network inspect $NET >/dev/null 2>&1 || docker network create $NET >/dev/null
docker rm -f $HOST >/dev/null 2>&1 || true
trap 'docker logs $HOST > build/tests-linux/host.log 2>&1 || true; docker rm -f $HOST >/dev/null 2>&1 || true' EXIT
mkdir -p build/tests-linux
docker run -d --name $HOST --network $NET moonlight360-test-host >/dev/null
docker run --rm --network $NET -v "$PWD":/work -w /work moonlight360-test-client sh -c "
    set -e
    B=/work/build/tests-linux
    # FFmpeg with the project's patch, built for this machine (as dev/vmx_test/decode.sh builds it for the PC).
    if [ ! -f \$B/prefix/lib/libavcodec.a ]; then
        mkdir -p \$B/ffmpeg && cd \$B/ffmpeg
        /work/third_party/ffmpeg/configure --prefix=\$B/prefix --disable-everything --disable-autodetect \
            --disable-programs --disable-doc --disable-avdevice --disable-avformat --disable-avfilter --disable-swscale \
            --disable-swresample --disable-network --enable-pthreads --enable-static --disable-shared --disable-asm \
            --enable-decoder=h264 --enable-parser=h264 --enable-decoder=mpeg2video --enable-parser=mpegvideo \
            --disable-debug >/dev/null
        make -j\$(nproc) >/dev/null 2>&1 && make install >/dev/null 2>&1
    fi
    cmake -S /work/tests/stream -B \$B/stream -G Ninja -DCMAKE_BUILD_TYPE=Release -DFFMPEG_PREFIX=\$B/prefix >/dev/null
    cmake --build \$B/stream 2>&1 | grep -E 'error|FAILED' || true
    rm -rf \$B/run && mkdir -p \$B/run && cd \$B/run
    # Sunshine takes a few seconds to come up.
    for i in \$(seq 1 60); do curl -sk -o /dev/null https://$HOST:47990 && break; sleep 1; done
    \$B/stream/stream_test $HOST $SECONDS_OF_VIDEO
"
