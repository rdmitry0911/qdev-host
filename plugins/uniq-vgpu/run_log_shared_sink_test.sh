#!/bin/bash
# D-QMU-LOG-DUAL-SINK-MACROS (plugin side): the production uniq-vgpu.c declares QMetal's shared log destination only
# when its bridge lines reach the ML fallback's stream (pvg_log_shared_sink_test.c).  The QMetal instance's vtable
# entries and the host's log service are boundary doubles.  No GPU, guest, Session, libmlapi or qdev-host process.
# QMETAL_INCLUDE: a QMetal include directory (the plugin's headers only); VFU_PREFIX: libvfio-user.
# SPDX-License-Identifier: LicenseRef-osxpve-binary
set -euo pipefail
qmetal_include=${QMETAL_INCLUDE:?QMETAL_INCLUDE=<QMetal include directory>}
vfu_prefix=${VFU_PREFIX:-$PWD/build/vfu}
output_dir=${OUTPUT_DIR:-/tmp/pvg-log-shared-sink-receipt}
mkdir -p "$output_dir"
# uniq-vgpu.c reaches the rest of the plugin (the Makefile's UNIQ_VGPU_SRC) and libvfio-user: link them as the plugin
# is linked, with the test's main instead of the plugin entry (as run_log_admission_test.sh does).
cc -std=gnu11 -O1 -g -Wall -Wno-unused-parameter -Wno-unused-function -ffunction-sections -fdata-sections -pthread \
  -I. -Iplugins/uniq-vgpu -I"$qmetal_include" -I"$vfu_prefix/include/vfio-user" \
  $(pkg-config --cflags glib-2.0) -o "$output_dir/log-shared-sink-test" plugins/uniq-vgpu/pvg_log_shared_sink_test.c \
  plugins/uniq-vgpu/pvg-memory.c plugins/uniq-vgpu/pvg-process-vm.c plugins/uniq-vgpu/pvg-dmabuf.c \
  plugins/uniq-vgpu/pvg-intx.c plugins/uniq-vgpu/pvg-display-size.c \
  -Wl,--gc-sections -L"$vfu_prefix/lib" -Wl,-rpath,"$vfu_prefix/lib" -lvfio-user \
  $(pkg-config --libs glib-2.0) -ldl -lm
timeout --signal=TERM --kill-after=3s 60s "$output_dir/log-shared-sink-test"
