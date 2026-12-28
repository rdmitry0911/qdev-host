#!/bin/bash
# D-MIRROR-PANEL-FREEZE B2 (lane L158): the uniq-vgpu scaler executor listener (scaler-sock=, pvg-scaler.c) and the
# production uniq-vgpu.c's arg, binder, open/close and dispatch hunks (pvg_scaler_test.c), against a stub executor and
# stand-in libmlapi shared objects (stub_a64v_lib.c + stub_scaler.c, boundary doubles of the qmu_* exports).  No GPU,
# guest, Session or qdev-host.  QMETAL_INCLUDE: a QMetal include directory; VFU_PREFIX: libvfio-user.
# SPDX-License-Identifier: LicenseRef-osxpve-binary
set -euo pipefail
qmetal_include=${QMETAL_INCLUDE:?QMETAL_INCLUDE=<QMetal include directory>}
vfu_prefix=${VFU_PREFIX:-$PWD/build/vfu}
output_dir=${OUTPUT_DIR:-}   # default: a private directory, removed at exit
[ -n "$output_dir" ] || { output_dir=$(mktemp -d /tmp/pvg-scaler.XXXXXX); trap 'rm -rf -- "${output_dir:?}"' EXIT; }
mkdir -p "$output_dir/fixture" "$output_dir/scratch"
stub() {   # stub NAME [extra sources]
  local name=$1; shift
  cc -std=gnu11 -O1 -g -Wall -fPIC -shared -Wl,-soname,"libmlapi-$name.so" -I"$qmetal_include" \
    plugins/uniq-vgpu/stub_a64v_lib.c plugins/uniq-vgpu/stub_a64v_query.c "$@" -o "$output_dir/fixture/$name.so"
}
stub sc_new plugins/uniq-vgpu/stub_scaler.c
stub sc_old
# P-15/P-16: -Wl,--wrap=send (below) routes the listener's answers through the test's __wrap_send (a held send).
# P-14: the throwing acquire double (C++, test-only)
c++ -O1 -g -Wall -ffunction-sections -fdata-sections -c plugins/uniq-vgpu/stub_throw_acquire.cpp \
  -o "$output_dir/stub_throw_acquire.o"
# the production admission boundary (pvg-admit.cpp, C++)
c++ -O1 -g -Wall -ffunction-sections -fdata-sections -Iplugins/uniq-vgpu -c plugins/uniq-vgpu/pvg-admit.cpp \
  -o "$output_dir/pvg-admit.o"
cc -std=gnu11 -O1 -g -Wall -Wno-unused-parameter -Wno-unused-function -ffunction-sections -fdata-sections -pthread \
  -I. -Iplugins/uniq-vgpu -I"$qmetal_include" -I"$vfu_prefix/include/vfio-user" \
  $(pkg-config --cflags glib-2.0) -o "$output_dir/scaler-test" plugins/uniq-vgpu/pvg_scaler_test.c \
  plugins/uniq-vgpu/pvg-scaler.c plugins/uniq-vgpu/pvg-memory.c plugins/uniq-vgpu/pvg-process-vm.c \
  plugins/uniq-vgpu/pvg-dmabuf.c plugins/uniq-vgpu/pvg-intx.c plugins/uniq-vgpu/pvg-display-size.c \
  plugins/uniq-vgpu/pvg-gpu-select.c "$output_dir/pvg-admit.o" "$output_dir/stub_throw_acquire.o" \
  -Wl,--gc-sections -Wl,--wrap=send -L"$vfu_prefix/lib" -Wl,-rpath,"$vfu_prefix/lib" -lvfio-user \
  $(pkg-config --libs glib-2.0) -ldl -lm -lstdc++
# P-09 (optional): SCALER_REAL_LIBMLAPI = a libmlapi.so with qmu_scaler_execute_v1, SCALER_OLD_LIBMLAPI = one without
# (each with its dependencies resolvable, e.g. by its RUNPATH); /dev/dri is the caller's to hide (no Session is made).
timeout --signal=TERM --kill-after=3s 60s "$output_dir/scaler-test" "$output_dir/fixture" "$output_dir/scratch" \
  "${SCALER_REAL_LIBMLAPI:-}" "${SCALER_OLD_LIBMLAPI:-}"
