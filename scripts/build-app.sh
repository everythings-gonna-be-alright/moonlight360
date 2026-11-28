#!/bin/bash
# Builds build/app/moonlight360.xex.
# Needs libxsdk.a, xsdk's host shader compiler and FFmpeg first:
#   scripts/build-xsdk.sh, scripts/build-ffmpeg.sh
# Run: docker run --rm -v "$PWD":/work moonlight-xsdk-toolchain /work/scripts/build-app.sh
set -euo pipefail

# Fixes to third-party code, as patch files (patches/<name>.patch -> the checkout it applies to). Idempotent.
apply_patch() {
  local dir=$1 patch=$2
  if git -C "$dir" apply --reverse --check "$patch" 2>/dev/null; then
    return   # already applied
  fi
  git -C "$dir" apply "$patch"
  echo "applied $(basename "$patch")"
}
apply_patch /work/third_party/moonlight-tv/core/moonlight-common-c \
  /work/patches/moonlight-common-c-mbedtls3-cbc-padding.patch
apply_patch /work/third_party/moonlight-tv/core/moonlight-common-c \
  /work/patches/moonlight-common-c-sdp-options.patch
# MPEG-2 (and H.263+) negotiation, a Sunshine protocol extension: ReenigneArcher/moonlight-common-c ed6b2da ported to
# this version, plus LiPreferLegacyVideoFormats.
apply_patch /work/third_party/moonlight-tv/core/moonlight-common-c \
  /work/patches/moonlight-common-c-legacy-codecs.patch
# AirPlay's receiver on the console: playfair and byteutils on a big-endian CPU, mDNS without multicast reception,
# no recvmsg, a non-blocking mirror socket (XAM's receive timeouts can lose data) and a check on frame sizes.
apply_patch /work/third_party/uxplay /work/patches/uxplay-xenon.patch
# SYSTEM_FLAGS for xsdk_add_xex (also applied by build-xsdk.sh): the title's INSECURE_SOCKETS flag.
apply_patch /work/third_party/xsdk /work/patches/xsdk-system-flags.patch
make -C /work/third_party/xsdk TOOLCHAIN=/opt/xsdk-gcc/bin/powerpc-xsdk-elf- build/host/libxsc.so >/dev/null
cmake -S /work/app -B /work/build/app -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=/work/third_party/xsdk/cmake/xsdk.cmake -DXSDK_TOOLCHAIN=/opt/xsdk-gcc \
  -DCMAKE_BUILD_TYPE=Release
# The build stamp (__DATE__ __TIME__) lives in these two: recompile them every build.
touch /work/app/src/main.c /work/app/src/ui/menu.c
cmake --build /work/build/app --target moonlight360
ls -la /work/build/app/moonlight360.xex
# The header's system flags must carry INSECURE_SOCKETS (0x40): an SDK without xsdk-system-flags.patch leaves it out
# without a word, and the console then refuses the app's first socket (AirPlay never starts; 2026-11-28).
python3 - <<'PY'
import struct, sys
d = open('/work/build/app/moonlight360.xex', 'rb').read(4096)
flags = next((struct.unpack('>I', d[28 + 8 * i:32 + 8 * i])[0] for i in range(struct.unpack('>I', d[20:24])[0])
              if struct.unpack('>I', d[24 + 8 * i:28 + 8 * i])[0] == 0x00030000), 0)
print('system flags 0x%x' % flags)
sys.exit(0 if flags & 0x40 else 'moonlight360.xex lacks the INSECURE_SOCKETS flag')
PY
# xost can drop a shader body silently, which hangs the GPU (scripts/check_shaders.py).
python3 /work/scripts/check_shaders.py /work/build/app/moonlight360_shaders.h
mkdir -p /work/build/app/dist
cp /work/build/app/moonlight360.xex /work/build/app/dist/
[ -f /work/build/app/dist/moonlight.ini ] || cp /work/app/moonlight.ini /work/build/app/dist/
ls -la /work/build/app/dist
