#!/bin/bash
# DISP-SLEEP-HANDLER-01 R3: the uniq-vgpu plugin as the PGDisplay client of QMetal's sleep (mode_change 0x0) and wake
# (the delivered mode re-sent, then new_frame_signal) over the unchanged version-5 qmu_extended ABI.  QMetal and
# frame_ready are boundary doubles.  QMETAL_SOURCE is a QMetal tree whose include/ is the version-5 header (e.g. main).
set -euo pipefail
qmetal_src=${QMETAL_SOURCE:?QMETAL_SOURCE=<QMetal tree with the version-5 qmu_extended header>}
vfu_prefix=${VFU_PREFIX:-/srv/project/apple-virgl-wt-cursor-frame0/evidence/runs/main-v83-prep/qdev-build/src/build/vfu}
output_dir=${OUTPUT_DIR:-}   # default: a private directory, removed at exit (concurrent runs never share one)
[ -n "$output_dir" ] || { output_dir=$(mktemp -d /tmp/pvg-display-sleep.XXXXXX); trap 'rm -rf -- "${output_dir:?}"' EXIT; }
mkdir -p "$output_dir"
cc -std=gnu11 -O1 -g -Wall -Wno-unused-parameter -ffunction-sections -fdata-sections -pthread \
  -I. -Iplugins/uniq-vgpu -I"$qmetal_src/include" -I"$vfu_prefix/include/vfio-user" \
  $(pkg-config --cflags glib-2.0) -c plugins/uniq-vgpu/pvg_display_sleep_contract_test.c \
  -o "$output_dir/test.o"
cc -pthread -Wl,--gc-sections -o "$output_dir/display-sleep-test" "$output_dir/test.o" \
  $(pkg-config --libs glib-2.0) -ldl
/usr/bin/time -p timeout --signal=TERM --kill-after=3s 15s "$output_dir/display-sleep-test"
