#!/bin/bash
# D-VM103-COMPLETION-LOG-RATE: production uniq-vgpu.c's per-frame display-completion line under the hot-path rate rule,
# the completion queue unchanged (pvg_completion_log_rate_test.c).  The host's log service is a boundary double.
# No GPU, guest, Session or qdev-host process.
# QMETAL_INCLUDE: a QMetal include directory (the plugin's headers only); VFU_PREFIX: libvfio-user.
# SPDX-License-Identifier: LicenseRef-osxpve-binary
set -euo pipefail
qmetal_include=${QMETAL_INCLUDE:?QMETAL_INCLUDE=<QMetal include directory>}
vfu_prefix=${VFU_PREFIX:-$PWD/build/vfu}
output_dir=${OUTPUT_DIR:-/tmp/pvg-completion-log-rate-receipt}
mkdir -p "$output_dir"
# Linked as run_log_admission_test.sh links the plugin, with the test's main instead of the plugin entry.
cc -std=gnu11 -O1 -g -Wall -Wno-unused-parameter -Wno-unused-function -ffunction-sections -fdata-sections -pthread \
  -I. -Iplugins/uniq-vgpu -I"$qmetal_include" -I"$vfu_prefix/include/vfio-user" \
  $(pkg-config --cflags glib-2.0) -o "$output_dir/completion-log-rate-test" plugins/uniq-vgpu/pvg_completion_log_rate_test.c \
  plugins/uniq-vgpu/pvg-memory.c plugins/uniq-vgpu/pvg-process-vm.c plugins/uniq-vgpu/pvg-dmabuf.c \
  plugins/uniq-vgpu/pvg-intx.c plugins/uniq-vgpu/pvg-display-size.c \
  -Wl,--gc-sections -L"$vfu_prefix/lib" -Wl,-rpath,"$vfu_prefix/lib" -lvfio-user \
  $(pkg-config --libs glib-2.0) -ldl -lm
timeout --signal=TERM --kill-after=3s 60s "$output_dir/completion-log-rate-test"
