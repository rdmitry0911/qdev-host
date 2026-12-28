#!/bin/bash
# D-PLUGIN-LOG-WARN-ADMIT: the production uniq-vgpu.c device log queue under a burst (pvg_log_admission_test.c).  The
# host's log service and two QMetal name helpers are boundary doubles.  No GPU, guest, Session or qdev-host process.
# QMETAL_INCLUDE: a QMetal include directory (the plugin's headers only); VFU_PREFIX: libvfio-user.
# SPDX-License-Identifier: LicenseRef-osxpve-binary
set -euo pipefail
qmetal_include=${QMETAL_INCLUDE:?QMETAL_INCLUDE=<QMetal include directory>}
vfu_prefix=${VFU_PREFIX:-$PWD/build/vfu}
output_dir=${OUTPUT_DIR:-/tmp/pvg-log-admission-receipt}
mkdir -p "$output_dir"
# The log path is in uniq-vgpu.c, which reaches the rest of the plugin (the Makefile's UNIQ_VGPU_SRC) and libvfio-user:
# link them as the plugin is linked, with the test's main instead of the plugin entry (as run_a64v_guard_test.sh does).
cc -std=gnu11 -O1 -g -Wall -Wno-unused-parameter -Wno-unused-function -ffunction-sections -fdata-sections -pthread \
  -I. -Iplugins/uniq-vgpu -I"$qmetal_include" -I"$vfu_prefix/include/vfio-user" \
  $(pkg-config --cflags glib-2.0) -o "$output_dir/log-admission-test" plugins/uniq-vgpu/pvg_log_admission_test.c \
  plugins/uniq-vgpu/pvg-memory.c plugins/uniq-vgpu/pvg-process-vm.c plugins/uniq-vgpu/pvg-dmabuf.c \
  plugins/uniq-vgpu/pvg-intx.c plugins/uniq-vgpu/pvg-display-size.c \
  -Wl,--gc-sections -L"$vfu_prefix/lib" -Wl,-rpath,"$vfu_prefix/lib" -lvfio-user \
  $(pkg-config --libs glib-2.0) -ldl -lm
timeout --signal=TERM --kill-after=3s 60s "$output_dir/log-admission-test"
