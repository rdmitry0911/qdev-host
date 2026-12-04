#!/bin/bash
# Build and run the test-only production-callback fixture, no real GPU or VM.
set -euo pipefail
qmetal_src=${QMETAL_SOURCE:-/srv/project/qmetal-wt-v49pkg-17f8d719e}
vfu_prefix=${VFU_PREFIX:-/srv/project/apple-virgl-wt-cursor-frame0/evidence/runs/main-v83-prep/qdev-build/src/build/vfu}
output_dir=${OUTPUT_DIR:-/tmp/pvg-intx-component-receipt}
mkdir -p "$output_dir"
cc -std=gnu11 -O1 -g -Wall -Wno-unused-parameter -ffunction-sections -fdata-sections -pthread \
  -I. -Iplugins/uniq-vgpu -I"$qmetal_src/include" -I"$vfu_prefix/include/vfio-user" \
  $(pkg-config --cflags glib-2.0) -c plugins/uniq-vgpu/pvg_intx_plugin_component_test.c \
  -o "$output_dir/component.o"
cc -std=gnu11 -O1 -g -Wall -ffunction-sections -fdata-sections -pthread \
  -Iplugins/uniq-vgpu -I"$vfu_prefix/include/vfio-user" \
  -c plugins/uniq-vgpu/pvg-intx.c -o "$output_dir/intx.o"
c++ -std=c++17 -O1 -g -Wall -ffunction-sections -fdata-sections -pthread \
  -I"$qmetal_src/src" -I"$qmetal_src/include" \
  -c plugins/uniq-vgpu/pvg_intx_status_bridge_test.cpp -o "$output_dir/bridge.o"
c++ -pthread -Wl,--gc-sections -o "$output_dir/component-test" \
  "$output_dir/component.o" "$output_dir/intx.o" "$output_dir/bridge.o" \
  -L"$vfu_prefix/lib" -lvfio-user -Wl,-rpath,"$vfu_prefix/lib" \
  $(pkg-config --libs glib-2.0) -ldl
/usr/bin/time -p timeout --signal=TERM --kill-after=3s 15s "$output_dir/component-test"
