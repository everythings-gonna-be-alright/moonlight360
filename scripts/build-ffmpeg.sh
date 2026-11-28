#!/bin/bash
# Cross-compiles a minimal FFmpeg (H.264 and MPEG-2 decoders + parsers, AAC and ALAC for AirPlay, pthreads) for xsdk, with AltiVec: the H.264 IDCTs, luma
# loop filter and qpel motion compensation in VMX. patches/ffmpeg-xenon-vmx128.patch takes out the vector integer
# multiplies Xenon lacks; the build fails if any are left (tools: objdump scan below).
# Run: docker run --rm -v "$PWD":/work moonlight-xsdk-toolchain /work/scripts/build-ffmpeg.sh
set -euo pipefail
# Another version's decoder beside this one (dev/scripts/build-verbench.sh): FFMPEG_SRC is its source, already
# patched, and FFMPEG_NAME names its build and prefix folders (build/ffmpeg-xsdk-vmx-NAME, build/prefix-xsdk-vmx-NAME).
SRC=${FFMPEG_SRC:-/work/third_party/ffmpeg}
SUFFIX=${FFMPEG_NAME:+-$FFMPEG_NAME}
BUILD=/work/build/ffmpeg-xsdk-vmx$SUFFIX
PREFIX=/work/build/prefix-xsdk-vmx$SUFFIX
if [ -z "${FFMPEG_SRC:-}" ]; then
cd /work/third_party/ffmpeg
if git apply --reverse --check /work/patches/ffmpeg-xenon-vmx128.patch 2>/dev/null; then :; else
  git apply /work/patches/ffmpeg-xenon-vmx128.patch && echo "applied ffmpeg-xenon-vmx128.patch"; fi
fi
XSDK=/work/third_party/xsdk
TC=/opt/xsdk-gcc/bin/powerpc-xsdk-elf-
mkdir -p "$BUILD" && cd "$BUILD"
# A build configured before MPEG-2 was added, or before the compiler went through scripts/xenon-cc.sh, is configured
# again.
grep -qs 'define CONFIG_MPEG2VIDEO_DECODER 1' config_components.h || rm -f config.h
# Or before AirPlay's sound (AAC with ELD, and ALAC) was.
grep -qs 'define CONFIG_ALAC_DECODER 1' config_components.h || rm -f config.h
grep -qs 'xenon-cc.sh' ffbuild/config.mak || { rm -f config.h; find . -name '*.o' -delete 2>/dev/null || true; }
if [ ! -f config.h ]; then
"$SRC"/configure \
  --prefix="$PREFIX" \
  --enable-cross-compile --cross-prefix="$TC" --cc=/work/scripts/xenon-cc.sh --arch=ppc --cpu=cell --target-os=none \
  --disable-everything --disable-autodetect --disable-programs --disable-doc \
  --disable-avdevice --disable-avformat --disable-avfilter --disable-swscale --disable-swresample \
  --disable-network --enable-pthreads --disable-w32threads --disable-os2threads \
  --disable-debug --disable-runtime-cpudetect --enable-static --disable-shared \
  --enable-altivec --disable-vsx --disable-power8 \
  --enable-decoder=h264 --enable-parser=h264 --enable-decoder=mpeg2video --enable-parser=mpegvideo \
  --enable-decoder=aac --enable-decoder=alac \
  --extra-cflags="-mcpu=cell -fno-pic -O3 -I$XSDK/include" \
  --extra-ldflags="-static -nostdlib -T $XSDK/src/xsdk.ld" \
  --extra-libs="-Wl,--start-group -lstdc++ $XSDK/build/libxsdk.a -lc -lm -lgcc -Wl,--end-group" \
  || { tail -60 ffbuild/config.log; exit 1; }
fi
grep -E 'define (HAVE_PTHREADS|HAVE_THREADS|HAVE_ALTIVEC|HAVE_BIGENDIAN) ' config.h
make -j"$(nproc)"
make install

# No instruction Xenon's VMX128 lacks may be left in what links (docs: README "Platform notes").
bad=$(/opt/xsdk-gcc/bin/powerpc-xsdk-elf-objdump -d "$PREFIX"/lib/libavcodec.a "$PREFIX"/lib/libavutil.a \
  | grep -cE '\s(vmladduhm|vmule[us][bh]|vmulo[us][bh]|vmsum[a-z]+|vsum[a-z0-9]+|vmhaddshs|vmhraddshs)\s' || true)
echo "instructions Xenon lacks: $bad"
[ "$bad" = 0 ]
# Nor a sign-extending 16-bit load, which scripts/xenon-cc.sh writes around.
slow=$(/opt/xsdk-gcc/bin/powerpc-xsdk-elf-objdump -d "$PREFIX"/lib/libavcodec.a "$PREFIX"/lib/libavutil.a \
  | grep -cE '\s(lha|lhax|lhau|lhaux)\s' || true)
echo "sign-extending 16-bit loads left: $slow"
