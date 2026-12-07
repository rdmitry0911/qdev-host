#!/bin/bash
# CPU-only production slot controls with a capturing QMetal boundary double.
set -euo pipefail
vfu_prefix=${VFU_PREFIX:-$PWD/build/vfu}
out=${OUTPUT_DIR:-/tmp/pvg-slot-origin-test}
: "${QMETAL_INCLUDE:?set QMETAL_INCLUDE to the reviewed QMetal headers}"
mkdir -p "$out"
cc -std=gnu11 -O1 -g -Wall -Wno-unused-parameter -ffunction-sections -fdata-sections -pthread \
  -I. -Iplugins/uniq-vgpu -I"$QMETAL_INCLUDE" -I"$vfu_prefix/include/vfio-user" \
  $(pkg-config --cflags glib-2.0) plugins/uniq-vgpu/pvg_slot_origin_test.c \
  plugins/uniq-vgpu/pvg-display-size.c -Wl,--gc-sections -o "$out/pvg-slot-origin-test" \
  $(pkg-config --libs glib-2.0) -lm -ldl
"$out/pvg-slot-origin-test"
