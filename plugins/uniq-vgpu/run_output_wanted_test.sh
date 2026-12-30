#!/bin/bash
# L178 OUTPUT-ON-DEMAND: the production uniq-vgpu.c as the maker of port 0's picture, told by the host whether anybody
# takes it (qdp v8 output_wanted).  QMetal's display calls and the host's frame_ready are boundary doubles; no GPU.
# QMETAL_SOURCE is a QMetal tree whose include/ matches this plugin (e.g. main).
# SPDX-License-Identifier: LicenseRef-osxpve-binary
set -euo pipefail
qmetal_src=${QMETAL_SOURCE:?QMETAL_SOURCE=<QMetal tree whose include/ matches this plugin>}
vfu_prefix=${VFU_PREFIX:-$PWD/build/vfu}
output_dir=${OUTPUT_DIR:-/tmp/pvg-output-wanted-receipt}
mkdir -p "$output_dir"
# The display path reaches the rest of the plugin (the Makefile's UNIQ_VGPU_SRC) and libvfio-user: link them as the
# plugin is linked, with the test's main instead of the plugin entry (as run_a64v_guard_test.sh does).
cc -std=gnu11 -O1 -g -Wall -Wno-unused-parameter -Wno-unused-function -ffunction-sections -fdata-sections -pthread \
  -I. -Iplugins/uniq-vgpu -I"$qmetal_src/include" -I"$vfu_prefix/include/vfio-user" \
  $(pkg-config --cflags glib-2.0) -o "$output_dir/output-wanted-test" plugins/uniq-vgpu/pvg_output_wanted_test.c \
  plugins/uniq-vgpu/pvg-memory.c plugins/uniq-vgpu/pvg-process-vm.c plugins/uniq-vgpu/pvg-dmabuf.c \
  plugins/uniq-vgpu/pvg-intx.c plugins/uniq-vgpu/pvg-display-size.c plugins/uniq-vgpu/pvg-gpu-select.c \
  -Wl,--gc-sections -L"$vfu_prefix/lib" -Wl,-rpath,"$vfu_prefix/lib" -lvfio-user \
  $(pkg-config --libs glib-2.0) -ldl -lm
/usr/bin/time -p timeout --signal=TERM --kill-after=3s 60s "$output_dir/output-wanted-test"
