#!/bin/sh
# Builds verbench (dev/bench/xsdk/verbench.c): build/bench-xsdk/verbench_prev.xex with the decoder of an earlier
# version of this project, and verbench.xex with the working tree's. Unlike its neighbours this runs on the Mac, as
# it reads the earlier version out of git, and starts the toolchain's container itself:
#   sh dev/scripts/build-verbench.sh [version]      a tag or commit, v0.4.1 if none is given
# Needs the working tree's FFmpeg built (scripts/build-ffmpeg.sh) and the clips (dev/make_detail_clips.sh).
set -e
cd "$(dirname "$0")/../.."
REF=${1:-v0.4.1}
SRC=build/ffmpeg-$REF-src
# The earlier decoder's source: FFmpeg as that version pinned it, with that version's patch.
if [ ! -f "$SRC/.patched" ]; then
    rm -rf "$SRC"
    mkdir -p "$SRC"
    commit=$(git ls-tree "$REF" third_party/ffmpeg | awk '{print $3}')
    git -C third_party/ffmpeg archive "$commit" | tar -x -C "$SRC"
    git show "$REF:patches/ffmpeg-xenon-vmx128.patch" > "build/ffmpeg-$REF.patch"
    patch -p1 -s -d "$SRC" < "build/ffmpeg-$REF.patch"
    touch "$SRC/.patched"
fi
docker run --rm -e FFMPEG_SRC="/work/$SRC" -e FFMPEG_NAME="$REF" -v "$PWD":/work moonlight-xsdk-toolchain \
    /work/scripts/build-ffmpeg.sh > "build/ffmpeg-$REF-build.log" 2>&1 || { tail -30 "build/ffmpeg-$REF-build.log"; exit 1; }
[ -f dev/bench/data/detail_sums.h ] || sh dev/make_detail_clips.sh
docker run --rm -v "$PWD":/work moonlight-xsdk-toolchain sh -c "
    set -e
    cmake -S /work/dev/bench/xsdk -B /work/build/bench-xsdk -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE=/work/third_party/xsdk/cmake/xsdk.cmake -DXSDK_TOOLCHAIN=/opt/xsdk-gcc \
        -DCMAKE_BUILD_TYPE=Release -DVERBENCH_PREV=$REF >/dev/null
    cmake --build /work/build/bench-xsdk --target verbench_prev verbench 2>&1 | grep -v 'xenia_scan: [A-Za-z_0-9.]*: 8'
    ls -la /work/build/bench-xsdk/verbench*.xex"
