#!/bin/bash
# L130 PANEL-MODES-01: production uniq-vgpu.c's primary-display list from the --kms panel, before a capturing QMetal
# boundary double (pvg_panel_modes_test.c).  CPU only: no Session, GPU or guest.
set -euo pipefail
vfu_prefix=${VFU_PREFIX:-$PWD/build/vfu}
out=${OUTPUT_DIR:-}   # default: a private directory, removed at exit (concurrent runs never share one)
[ -n "$out" ] || { out=$(mktemp -d /tmp/pvg-panel-modes.XXXXXX); trap 'rm -rf -- "${out:?}"' EXIT; }
: "${QMETAL_INCLUDE:?set QMETAL_INCLUDE to the reviewed QMetal headers}"
mkdir -p "$out"
cc -std=gnu11 -O1 -g -Wall -Wno-unused-parameter -ffunction-sections -fdata-sections -pthread \
  -I. -Iplugins/uniq-vgpu -I"$QMETAL_INCLUDE" -I"$vfu_prefix/include/vfio-user" \
  $(pkg-config --cflags glib-2.0) plugins/uniq-vgpu/pvg_panel_modes_test.c \
  plugins/uniq-vgpu/pvg-display-size.c plugins/uniq-vgpu/pvg-gpu-select.c -Wl,--gc-sections -o "$out/pvg-panel-modes-test" \
  $(pkg-config --libs glib-2.0) -lm -ldl
timeout --signal=TERM --kill-after=3s 60s "$out/pvg-panel-modes-test"
