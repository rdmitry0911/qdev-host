#!/bin/bash
# D-QDEV-RESET-FAILED-REARM (lane L165): pvg_reset after a failed QMetal device reset, and the recovery through the
# production reload path (pvg_reset_rearm_test.c): the production uniq-vgpu.c (with its test hooks,
# UNIQ_VGPU_TEST_HOOKS, as the test-only plugin) against a test vtable of libmlapi entries and stand-in libmlapi
# shared objects (stub_reset_successor.c, boundary doubles) and a real libvfio-user context (never attached).  No GPU,
# Vulkan, QMetal Session, guest or QEMU.  QMETAL_INCLUDE: a QMetal include directory; VFU_PREFIX: libvfio-user;
# OUTPUT_DIR: the binary, the fixture/ stand-ins and the context's socket (default: a new directory under /tmp, named
# below and kept; the test's own socket is removed by libvfio-user at the end).
# SPDX-License-Identifier: LicenseRef-osxpve-binary
set -euo pipefail
qmetal_include=${QMETAL_INCLUDE:?QMETAL_INCLUDE=<QMetal include directory>}
vfu_prefix=${VFU_PREFIX:-$PWD/build/vfu}
output_dir=${OUTPUT_DIR:-$(mktemp -d /tmp/pvg-reset-rearm.XXXXXX)}
mkdir -p "$output_dir/fixture"
echo "output directory: $output_dir"
stub() {   # stub NAME -D...: a stand-in libmlapi with the SONAME the reload's unique-SONAME copy stamps
  local name=$1; shift
  cc -std=gnu11 -O1 -g -Wall -fPIC -shared -Wl,-soname,libmlapi.so -Iplugins/uniq-vgpu "$@" \
    plugins/uniq-vgpu/stub_reset_successor.c -o "$output_dir/fixture/$name.so"
}
stub succ_plain
stub succ_susp       -DSTUB_SUCC_SUSPEND
stub succ_refuse     -DSTUB_SUCC_SUSPEND -DSTUB_SUCC_RESUME_REFUSE
stub succ_refuse_arm -DSTUB_SUCC_SUSPEND -DSTUB_SUCC_RESUME_REFUSE -DSTUB_SUCC_ARM_REPLAY_FAILURE
stub succ_didresume_fail -DSTUB_SUCC_SUSPEND -DSTUB_SUCC_DID_RESUME_FAIL
stub succ_ingress    -DSTUB_SUCC_SUSPEND -DSTUB_SUCC_INGRESS
stub succ_noreset    -DSTUB_SUCC_NO_RESET
stub succ_vk         -DSTUB_SUCC_NO_RESET -DSTUB_SUCC_VULKAN
c++ -O1 -g -Wall -ffunction-sections -fdata-sections -Iplugins/uniq-vgpu -c plugins/uniq-vgpu/pvg-admit.cpp \
  -o "$output_dir/pvg-admit.o"
# The test hook is exported from the executable so succ_refuse_arm.so binds it (its weak reference).
cc -std=gnu11 -O1 -g -Wall -Wno-unused-parameter -Wno-unused-function -ffunction-sections -fdata-sections -pthread \
  -I. -Iplugins/uniq-vgpu -I"$qmetal_include" -I"$vfu_prefix/include/vfio-user" \
  $(pkg-config --cflags glib-2.0) -o "$output_dir/reset-rearm-test" plugins/uniq-vgpu/pvg_reset_rearm_test.c \
  plugins/uniq-vgpu/pvg-scaler.c plugins/uniq-vgpu/pvg-memory.c plugins/uniq-vgpu/pvg-process-vm.c \
  plugins/uniq-vgpu/pvg-dmabuf.c plugins/uniq-vgpu/pvg-intx.c plugins/uniq-vgpu/pvg-display-size.c \
  plugins/uniq-vgpu/pvg-gpu-select.c "$output_dir/pvg-admit.o" \
  -Wl,--gc-sections -Wl,--export-dynamic-symbol=uniq_vgpu_test_fail_slot_replays \
  -L"$vfu_prefix/lib" -Wl,-rpath,"$vfu_prefix/lib" -lvfio-user \
  $(pkg-config --libs glib-2.0) -ldl -lm -lstdc++
timeout --signal=TERM --kill-after=3s 60s "$output_dir/reset-rearm-test" "$output_dir"
