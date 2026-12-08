#!/bin/bash
# KMS-ZC-CACHE-01 R2 (lane L123): production scanout producer, dma-buf CPU-access bracket of every slot write before its
# publication. QMetal's terminal read and frame_ready are boundary doubles; /dev/udmabuf and DMA_BUF_IOCTL_SYNC are the
# real kernel's. Exit 77: no usable /dev/udmabuf.
set -euo pipefail
# QMETAL_SOURCE (required): a QMetal tree whose include/ matches this tree's plugin (e.g. QMetal main or its pinned
# include archive).  There is no default: the old one (qmetal-wt-v49pkg-17f8d719e) no longer compiles against main.
qmetal_src=${QMETAL_SOURCE:?QMETAL_SOURCE=<QMetal tree whose include/ matches this plugin, e.g. QMetal main> is required}
vfu_prefix=${VFU_PREFIX:-/srv/project/apple-virgl-wt-cursor-frame0/evidence/runs/main-v83-prep/qdev-build/src/build/vfu}
output_dir=${OUTPUT_DIR:-}   # default: a private directory, removed at exit (concurrent runs never share one)
[ -n "$output_dir" ] || { output_dir=$(mktemp -d /tmp/pvg-scanout-cache.XXXXXX); trap 'rm -rf -- "${output_dir:?}"' EXIT; }
mkdir -p "$output_dir"
cc -std=gnu11 -O1 -g -Wall -Wno-unused-parameter -ffunction-sections -fdata-sections -pthread \
  -I. -Iplugins/uniq-vgpu -I"$qmetal_src/include" -I"$vfu_prefix/include/vfio-user" \
  $(pkg-config --cflags glib-2.0) -c plugins/uniq-vgpu/pvg_scanout_cache_contract_test.c \
  -o "$output_dir/test.o"
cc -pthread -Wl,--gc-sections -o "$output_dir/cache-test" "$output_dir/test.o" \
  $(pkg-config --libs glib-2.0) -ldl
/usr/bin/time -p timeout --signal=TERM --kill-after=3s 15s "$output_dir/cache-test"
