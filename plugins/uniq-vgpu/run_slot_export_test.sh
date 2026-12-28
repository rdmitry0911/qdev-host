#!/bin/bash
# L118 U6b-1 DISP-SLOT-EXPORT-01: the production uniq-vgpu.c as the per-port display client of QMetal (DISP-PORT-FRAMES-01
# U3/U3b) and the producer of each slot's scanout (qdp v5 get_scanout_port / frame_ready_port).  QMetal's display calls
# and the host's services are boundary doubles.  QMETAL_SOURCE is a QMetal tree whose include/ has the per-port
# callback record (qmu_display_port_callbacks, QMU_DISPLAY_PORT_CALLBACKS_ABI_MAGIC: L124 U3 R2), e.g.
# origin/lane/l124-u3c-disp-port-wake-20261207.
# SPDX-License-Identifier: LicenseRef-osxpve-binary
set -euo pipefail
qmetal_src=${QMETAL_SOURCE:?QMETAL_SOURCE=<QMetal tree with the DISP-PORT-FRAMES-01 header>}
vfu_prefix=${VFU_PREFIX:-$PWD/build/vfu}
output_dir=${OUTPUT_DIR:-/tmp/pvg-slot-export-receipt}
mkdir -p "$output_dir"
# The display path reaches the rest of the plugin (the Makefile's UNIQ_VGPU_SRC) and libvfio-user: link them as the
# plugin is linked, with the test's main instead of the plugin entry (as run_a64v_guard_test.sh does).
cc -std=gnu11 -O1 -g -Wall -Wno-unused-parameter -Wno-unused-function -ffunction-sections -fdata-sections -pthread \
  -I. -Iplugins/uniq-vgpu -I"$qmetal_src/include" -I"$vfu_prefix/include/vfio-user" \
  $(pkg-config --cflags glib-2.0) -o "$output_dir/slot-export-test" plugins/uniq-vgpu/pvg_slot_export_test.c \
  plugins/uniq-vgpu/pvg-memory.c plugins/uniq-vgpu/pvg-process-vm.c plugins/uniq-vgpu/pvg-dmabuf.c \
  plugins/uniq-vgpu/pvg-intx.c plugins/uniq-vgpu/pvg-display-size.c plugins/uniq-vgpu/pvg-gpu-select.c \
  -Wl,--gc-sections -L"$vfu_prefix/lib" -Wl,-rpath,"$vfu_prefix/lib" -lvfio-user \
  $(pkg-config --libs glib-2.0) -ldl -lm
/usr/bin/time -p timeout --signal=TERM --kill-after=3s 60s "$output_dir/slot-export-test"
