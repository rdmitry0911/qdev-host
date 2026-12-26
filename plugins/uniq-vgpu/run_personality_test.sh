#!/bin/bash
# L153 U1-A: the production uniq-vgpu.c declares the eee1 guest personality (QMetal QMU-GUEST-PERSONALITY-01) when it
# creates a Session, only for device-id=0xeee1 (pvg_personality_test.c), against stand-in libmlapi shared objects
# (stub_a64v_lib.c + stub_personality.c, boundary doubles of the qmu_* exports).  No GPU, guest, Session or qdev-host.
# QMETAL_INCLUDE: a QMetal include directory with qmu_guest_personality (QMetal main 4a7520464 or later);
# VFU_PREFIX: libvfio-user.
# SPDX-License-Identifier: LicenseRef-osxpve-binary
set -euo pipefail
qmetal_include=${QMETAL_INCLUDE:?QMETAL_INCLUDE=<QMetal include directory with qmu_guest_personality>}
vfu_prefix=${VFU_PREFIX:-$PWD/build/vfu}
output_dir=${OUTPUT_DIR:-}   # default: a private directory, removed at exit
[ -n "$output_dir" ] || { output_dir=$(mktemp -d /tmp/pvg-personality.XXXXXX); trap 'rm -rf -- "${output_dir:?}"' EXIT; }
mkdir -p "$output_dir/fixture"
stub() {   # stub NAME [extra sources]
  local name=$1; shift
  cc -std=gnu11 -O1 -g -Wall -fPIC -shared -Wl,-soname,"libmlapi-$name.so" -I"$qmetal_include" \
    plugins/uniq-vgpu/stub_a64v_lib.c plugins/uniq-vgpu/stub_a64v_query.c "$@" -o "$output_dir/fixture/$name.so"
}
stub pd_pred plugins/uniq-vgpu/stub_personality.c
stub pd_succ plugins/uniq-vgpu/stub_personality.c
stub pd_old
cc -std=gnu11 -O1 -g -Wall -Wno-unused-parameter -Wno-unused-function -ffunction-sections -fdata-sections -pthread \
  -I. -Iplugins/uniq-vgpu -I"$qmetal_include" -I"$vfu_prefix/include/vfio-user" \
  $(pkg-config --cflags glib-2.0) -o "$output_dir/personality-test" plugins/uniq-vgpu/pvg_personality_test.c \
  plugins/uniq-vgpu/pvg-memory.c plugins/uniq-vgpu/pvg-process-vm.c plugins/uniq-vgpu/pvg-dmabuf.c \
  plugins/uniq-vgpu/pvg-intx.c plugins/uniq-vgpu/pvg-display-size.c plugins/uniq-vgpu/pvg-gpu-select.c \
  -Wl,--gc-sections -L"$vfu_prefix/lib" -Wl,-rpath,"$vfu_prefix/lib" -lvfio-user \
  $(pkg-config --libs glib-2.0) -ldl -lm
timeout --signal=TERM --kill-after=3s 60s "$output_dir/personality-test" "$output_dir/fixture"
