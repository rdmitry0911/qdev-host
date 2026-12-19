#!/bin/bash
# D-QDEV-RESET-FAILED-REARM (lane L165): pvg_reset after a failed QMetal device reset (pvg_reset_rearm_test.c): the
# production uniq-vgpu.c against a test vtable of libmlapi entries (boundary doubles) and a real libvfio-user context
# (never attached).  No GPU, Session, guest or QEMU.  QMETAL_INCLUDE: a QMetal include directory; VFU_PREFIX:
# libvfio-user; OUTPUT_DIR: the binary and the context's socket (default: a new directory under /tmp, named below and
# kept; the test's own socket is removed by libvfio-user at the end).
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail
qmetal_include=${QMETAL_INCLUDE:?QMETAL_INCLUDE=<QMetal include directory>}
vfu_prefix=${VFU_PREFIX:-$PWD/build/vfu}
output_dir=${OUTPUT_DIR:-$(mktemp -d /tmp/pvg-reset-rearm.XXXXXX)}
mkdir -p "$output_dir"
echo "output directory: $output_dir"
c++ -O1 -g -Wall -ffunction-sections -fdata-sections -Iplugins/uniq-vgpu -c plugins/uniq-vgpu/pvg-admit.cpp \
  -o "$output_dir/pvg-admit.o"
cc -std=gnu11 -O1 -g -Wall -Wno-unused-parameter -Wno-unused-function -ffunction-sections -fdata-sections -pthread \
  -I. -Iplugins/uniq-vgpu -I"$qmetal_include" -I"$vfu_prefix/include/vfio-user" \
  $(pkg-config --cflags glib-2.0) -o "$output_dir/reset-rearm-test" plugins/uniq-vgpu/pvg_reset_rearm_test.c \
  plugins/uniq-vgpu/pvg-scaler.c plugins/uniq-vgpu/pvg-memory.c plugins/uniq-vgpu/pvg-process-vm.c \
  plugins/uniq-vgpu/pvg-dmabuf.c plugins/uniq-vgpu/pvg-intx.c plugins/uniq-vgpu/pvg-display-size.c \
  plugins/uniq-vgpu/pvg-gpu-select.c "$output_dir/pvg-admit.o" \
  -Wl,--gc-sections -L"$vfu_prefix/lib" -Wl,-rpath,"$vfu_prefix/lib" -lvfio-user \
  $(pkg-config --libs glib-2.0) -ldl -lm -lstdc++
timeout --signal=TERM --kill-after=3s 30s "$output_dir/reset-rearm-test" "$output_dir"
