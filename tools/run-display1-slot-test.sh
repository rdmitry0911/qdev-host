#!/bin/bash
# L118 U6b-1 DISP-SLOT-EXPORT-01: build and run tools/display1-slot-test.c (production qdev-host.c display core and
# Display1 servers in front of a qdp v5 plugin double serving port 0 and slots 1, 2; a GDBus Display1 client in a
# forked process).  Linked as tools/run-display-verb-test.sh links its harness.  No plugin, device, guest or monitor.
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail
vfu_prefix=${VFU_PREFIX:-$PWD/build/vfu}
output_dir=${OUTPUT_DIR:-/tmp/display1-slot-receipt}
mkdir -p "$output_dir"
cflags="-std=gnu11 -O1 -g -Wall -Wno-unused-parameter -ffunction-sections -fdata-sections -pthread -I. ${EXTRA_CFLAGS:-}"
cc $cflags -I"$vfu_prefix/include/vfio-user" $(pkg-config --cflags gio-unix-2.0 glib-2.0 libdrm) \
  -c tools/display1-slot-test.c -o "$output_dir/host.o"
cc $cflags -DKPT_LIB $(pkg-config --cflags glib-2.0 libdrm) -c tools/kms-panel-test.c -o "$output_dir/kpt.o"
cc $cflags $(pkg-config --cflags gio-unix-2.0 glib-2.0) -c dbus/dbus-display1.c -o "$output_dir/dbus.o"
cc $cflags $(pkg-config --cflags glib-2.0) -c qdp-host-async.c -o "$output_dir/async.o"
cc $cflags -c qdp-log-format.c -o "$output_dir/fmt.o"
cc $cflags -c screen-dump.c -o "$output_dir/dump.o"
cc $cflags -c panel-owner.c -o "$output_dir/owner.o"
cc -pthread ${EXTRA_CFLAGS:-} -Wl,--gc-sections -Wl,--wrap=fopen -o "$output_dir/display1-slot-test" \
  "$output_dir/host.o" "$output_dir/kpt.o" "$output_dir/dbus.o" "$output_dir/async.o" "$output_dir/fmt.o" \
  "$output_dir/dump.o" "$output_dir/owner.o" $(pkg-config --libs gio-unix-2.0 glib-2.0 libdrm) \
  -lm -ldl -L"$vfu_prefix/lib" -lvfio-user -Wl,-rpath,"$vfu_prefix/lib"
# L118 U6b-1 R4 SC-02 / SC-05: a guest on BAR0 (tools/vfu-test-client) and the test-v2 plugin serving it, as L124
# PANEL-BAR0-01's run-panel-handover-test.sh builds them
cc $cflags -I"$vfu_prefix/include/vfio-user" -o "$output_dir/vfu-test-client" tools/vfu-test-client.c -lpthread
cc $cflags -fPIC -shared -I"$vfu_prefix/include/vfio-user" -o "$output_dir/test-v2.so" plugins/test-v2/test-v2.c \
  -L"$vfu_prefix/lib" -lvfio-user -Wl,-rpath,"$vfu_prefix/lib" -lpthread
timeout --signal=TERM --kill-after=3s 180s "$output_dir/display1-slot-test" "$output_dir/vfu-test-client" \
  "$output_dir/test-v2.so"
