#!/bin/bash
# D-DISPD1-FINAL-RELEASE: production scanout producer, DISP-D1 destination returned at the frame final release. QMetal frame/attach/release and frame_ready are boundary doubles.
set -euo pipefail
# QMETAL_SOURCE (required): a QMetal tree whose include/ matches this tree's plugin (e.g. QMetal main or its pinned
# include archive).  There is no default: the old one (qmetal-wt-v49pkg-17f8d719e) no longer compiles against main.
qmetal_src=${QMETAL_SOURCE:?QMETAL_SOURCE=<QMetal tree whose include/ matches this plugin, e.g. QMetal main> is required}
vfu_prefix=${VFU_PREFIX:-/srv/project/apple-virgl-wt-cursor-frame0/evidence/runs/main-v83-prep/qdev-build/src/build/vfu}
output_dir=${OUTPUT_DIR:-}   # default: a private directory, removed at exit (concurrent runs never share one)
[ -n "$output_dir" ] || { output_dir=$(mktemp -d /tmp/pvg-scanout-final-release.XXXXXX); trap 'rm -rf -- "${output_dir:?}"' EXIT; }
mkdir -p "$output_dir"
cc -std=gnu11 -O1 -g -Wall -Wno-unused-parameter -ffunction-sections -fdata-sections -pthread \
  -I. -Iplugins/uniq-vgpu -I"$qmetal_src/include" -I"$vfu_prefix/include/vfio-user" \
  $(pkg-config --cflags glib-2.0) -c plugins/uniq-vgpu/pvg_scanout_final_release_test.c \
  -o "$output_dir/test.o"
cc -pthread -Wl,--gc-sections -o "$output_dir/final-release-test" "$output_dir/test.o" \
  $(pkg-config --libs glib-2.0) -ldl
/usr/bin/time -p timeout --signal=TERM --kill-after=3s 15s "$output_dir/final-release-test"
