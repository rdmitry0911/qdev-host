#!/bin/bash
# ARM64-G2 successor guard: the production uniq-vgpu.c reload op against stand-in libmlapi shared objects
# (stub_a64v_lib.c, boundary doubles of the qmu_* exports).  No GPU, guest, Session or qdev-host process.
set -euo pipefail
# QMETAL_SOURCE (required): a QMetal tree whose include/ matches this tree's plugin (e.g. QMetal main or its pinned
# include archive).  There is no default: the old one (qmetal-wt-v49pkg-17f8d719e) no longer compiles against main.
qmetal_src=${QMETAL_SOURCE:?QMETAL_SOURCE=<QMetal tree whose include/ matches this plugin, e.g. QMetal main> is required}
vfu_prefix=${VFU_PREFIX:-/srv/project/apple-virgl-wt-cursor-frame0/evidence/runs/main-v83-prep/qdev-build/src/build/vfu}
output_dir=${OUTPUT_DIR:-}   # default: a private directory, removed at exit (concurrent runs never share one)
[ -n "$output_dir" ] || { output_dir=$(mktemp -d /tmp/pvg-a64v-guard.XXXXXX); trap 'rm -rf -- "${output_dir:?}"' EXIT; }
mkdir -p "$output_dir/fixture"
stub() {   # stub NAME -D...
  local name=$1; shift
  cc -std=gnu11 -O1 -g -Wall -fPIC -shared -Wl,-soname,libmlapi.so -I"$qmetal_src/include" "$@" \
    plugins/uniq-vgpu/stub_a64v_lib.c plugins/uniq-vgpu/stub_a64v_query.c \
    -o "$output_dir/fixture/$name.so"
}
stub pred_armed   -DSTUB_SUSPEND=1 -DSTUB_A64V_QUERY=1
stub pred_unarmed -DSTUB_SUSPEND=1 -DSTUB_A64V_QUERY=2
stub pred_error   -DSTUB_SUSPEND=1 -DSTUB_A64V_QUERY=3
stub pred_noquery -DSTUB_SUSPEND=1 -DSTUB_A64V_QUERY=0
stub succ_noabi
stub succ_abi0    -DSTUB_A64V_ABI=0
stub succ_abi1    -DSTUB_A64V_ABI=1
# The reload path reaches the rest of the plugin (the Makefile's UNIQ_VGPU_SRC) and libvfio-user: link them as the
# plugin is linked, with the test's main instead of the plugin entry.
cc -std=gnu11 -O1 -g -Wall -Wno-unused-parameter -Wno-unused-function -ffunction-sections -fdata-sections -pthread \
  -I. -Iplugins/uniq-vgpu -I"$qmetal_src/include" -I"$vfu_prefix/include/vfio-user" \
  $(pkg-config --cflags glib-2.0) -o "$output_dir/a64v-guard-test" plugins/uniq-vgpu/pvg_a64v_guard_test.c \
  plugins/uniq-vgpu/pvg-memory.c plugins/uniq-vgpu/pvg-process-vm.c plugins/uniq-vgpu/pvg-dmabuf.c \
  plugins/uniq-vgpu/pvg-intx.c plugins/uniq-vgpu/pvg-display-size.c plugins/uniq-vgpu/pvg-gpu-select.c \
  -Wl,--gc-sections -L"$vfu_prefix/lib" -Wl,-rpath,"$vfu_prefix/lib" -lvfio-user \
  $(pkg-config --libs glib-2.0) -ldl -lm
/usr/bin/time -p timeout --signal=TERM --kill-after=3s 120s "$output_dir/a64v-guard-test" "$output_dir/fixture"
