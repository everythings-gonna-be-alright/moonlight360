#!/bin/sh
# Many clips through dev/vmx_test/decode.sh's two decoders (run that first: it builds them), every way the console
# decodes: slice threads, frame threads (AirPlay), and slice threads with AV_CODEC_FLAG2_FAST (the app, for a stream
# of several slices: edges between slices are not deblocked, so the PC's picture comes from six threads too).
# One line a clip that differs, then a count. Usage: sweep.sh clips...
# With TUNE=n, the PowerPC decoder's ff_xenon_tune is n (to try an experiment that isn't its default).
# With SLICES=n, both decoders take a frame's slices from a queue, as the app does (AVCodecContext.slices).
set -e
cd "$(dirname "$0")/../.."
list=build/vmx_test/sweep.txt
: > "$list"
for clip in "$@"; do
    echo "$clip plain 1 $(build/vmx_test/decode_check_pc "$clip" 1 0)" >> "$list"
    echo "$clip frame 1 $(build/vmx_test/decode_check_pc "$clip" 1 0)" >> "$list"
    echo "$clip fast 6 $(FAST=1 build/vmx_test/decode_check_pc "$clip" 6 0)" >> "$list"
done
docker run --rm -e TUNE -e SLICES -v "$PWD":/work -w /work moonlight-vmx-test sh -c '
  fail=0; runs=0
  while read -r clip mode threads want; do
      for t in 1 6; do
          [ "$mode" = fast ] && [ $t = 1 ] && continue
          case $mode in
              frame) got=$(FRAME_THREADS=1 qemu-ppc -cpu 7400 build/vmx_test/decode_check_ppc "$clip" $t 0 0 $TUNE) ;;
              fast) got=$(FAST=1 qemu-ppc -cpu 7400 build/vmx_test/decode_check_ppc "$clip" $t 0 0 $TUNE) ;;
              *) got=$(qemu-ppc -cpu 7400 build/vmx_test/decode_check_ppc "$clip" $t 0 0 $TUNE) ;;
          esac
          runs=$((runs + 1))
          [ "$got" = "$want" ] || { echo "DIFFERENT: $(basename "$clip"), $mode, $t thread(s): $got (PC: $want)"; fail=1; }
      done
  done < '"$list"'
  [ $fail = 0 ] && echo "PASS: $runs decodes match the PC" || { echo "FAIL ($runs decodes)"; exit 1; }'
