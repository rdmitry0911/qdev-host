#!/bin/bash
# UVG-CURSOR-SPACE-01 (apple-virgl L61, D-CURSOR-1X-EDGE): production uniq-vgpu get_cursor, the PG cursor position in
# scanout pixels. QMetal's cursor-position read is the one boundary double. No GPU, guest or host process.
set -euo pipefail
qmetal_include=${QMETAL_INCLUDE:-/srv/project/_l61_qinc/include}
# the vendored libvfio-user's headers of this tree (vfu_irq_trigger_index); only declarations are used
vfu_include=${VFU_INCLUDE:-third_party/libvfio-user/include}
output_dir=${OUTPUT_DIR:-}   # default: a private directory, removed at exit (concurrent runs never share one)
[ -n "$output_dir" ] || { output_dir=$(mktemp -d /tmp/pvg-cursor-space.XXXXXX); trap 'rm -rf -- "${output_dir:?}"' EXIT; }
mkdir -p "$output_dir"
cc -std=gnu11 -O1 -g -Wall -Wno-unused-parameter -ffunction-sections -fdata-sections -pthread \
  -I. -Iplugins/uniq-vgpu -I"$qmetal_include" -I"$vfu_include" \
  $(pkg-config --cflags glib-2.0) -c plugins/uniq-vgpu/pvg_cursor_space_test.c \
  -o "$output_dir/test.o"
# the plugin's own display-size unit, as the plugin links it (Makefile UNIQ_VGPU_SRC)
cc -std=gnu11 -O1 -g -Wall -Wno-unused-parameter -ffunction-sections -fdata-sections \
  -I. -Iplugins/uniq-vgpu -I"$qmetal_include" -I"$vfu_include" \
  -c plugins/uniq-vgpu/pvg-display-size.c -o "$output_dir/display-size.o"
cc -pthread -Wl,--gc-sections -o "$output_dir/cursor-space-test" "$output_dir/test.o" "$output_dir/display-size.o" \
  $(pkg-config --libs glib-2.0) -ldl -lm
/usr/bin/time -p timeout --signal=TERM --kill-after=3s 30s "$output_dir/cursor-space-test"
