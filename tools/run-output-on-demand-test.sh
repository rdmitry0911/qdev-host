#!/bin/bash
# L178 OUTPUT-ON-DEMAND: build and run tools/output-on-demand-test.c (production qdev-host.c: Display1 server, control
# socket, dumps, panel transitions; kms-sink.c on the DRM doubles of tools/kms-panel-test.c) in front of a qdp v7 plugin
# double.  Linked as tools/run-display1-slot-test.sh links its harness.  No plugin, device, guest or monitor.
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail
vfu_prefix=${VFU_PREFIX:-$PWD/build/vfu}
output_dir=${OUTPUT_DIR:-/tmp/output-on-demand-receipt}
mkdir -p "$output_dir"
cflags="-std=gnu11 -O1 -g -Wall -Wno-unused-parameter -Wno-unused-function -ffunction-sections -fdata-sections -pthread -I. ${EXTRA_CFLAGS:-}"
cc $cflags -I"$vfu_prefix/include/vfio-user" $(pkg-config --cflags gio-unix-2.0 glib-2.0 libdrm) \
  -c tools/output-on-demand-test.c -o "$output_dir/host.o"
cc $cflags -DKPT_LIB $(pkg-config --cflags glib-2.0 libdrm) -c tools/kms-panel-test.c -o "$output_dir/kpt.o"
cc $cflags $(pkg-config --cflags gio-unix-2.0 glib-2.0) -c dbus/dbus-display1.c -o "$output_dir/dbus.o"
cc $cflags $(pkg-config --cflags glib-2.0) -c qdp-host-async.c -o "$output_dir/async.o"
cc $cflags -c qdp-log-format.c -o "$output_dir/fmt.o"
cc $cflags -c screen-dump.c -o "$output_dir/dump.o"
cc $cflags -c panel-owner.c -o "$output_dir/owner.o"
cc -pthread ${EXTRA_CFLAGS:-} -Wl,--gc-sections -Wl,--wrap=fopen -o "$output_dir/output-on-demand-test" \
  "$output_dir/host.o" "$output_dir/kpt.o" "$output_dir/dbus.o" "$output_dir/async.o" "$output_dir/fmt.o" \
  "$output_dir/dump.o" "$output_dir/owner.o" $(pkg-config --libs gio-unix-2.0 glib-2.0 libdrm) \
  -lm -ldl -L"$vfu_prefix/lib" -lvfio-user -Wl,-rpath,"$vfu_prefix/lib"
timeout --signal=TERM --kill-after=3s 180s "$output_dir/output-on-demand-test"
