#!/bin/bash
# L118 U6a: build and run tools/display-verb-test.c (production qdev-host.c ctl_command + display-verb.c in front of a
# qdp v5 plugin double), linked as tools/run-panel-handover-test.sh links its harness.  No plugin, device or guest.
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail
vfu_prefix=${VFU_PREFIX:-$PWD/build/vfu}
output_dir=${OUTPUT_DIR:-}   # default: a private directory, removed at exit (concurrent runs never share one)
[ -n "$output_dir" ] || { output_dir=$(mktemp -d /tmp/display-verb.XXXXXX); trap 'rm -rf -- "${output_dir:?}"' EXIT; }
mkdir -p "$output_dir"
cflags="-std=gnu11 -O1 -g -Wall -Wno-unused-parameter -ffunction-sections -fdata-sections -pthread -I. ${EXTRA_CFLAGS:-}"
cc $cflags -I"$vfu_prefix/include/vfio-user" $(pkg-config --cflags gio-unix-2.0 glib-2.0 libdrm) \
  -c tools/display-verb-test.c -o "$output_dir/host.o"
cc $cflags -DKPT_LIB $(pkg-config --cflags glib-2.0 libdrm) -c tools/kms-panel-test.c -o "$output_dir/kpt.o"
cc $cflags $(pkg-config --cflags gio-unix-2.0 glib-2.0) -c dbus/dbus-display1.c -o "$output_dir/dbus.o"
cc $cflags $(pkg-config --cflags glib-2.0) -c qdp-host-async.c -o "$output_dir/async.o"
cc $cflags -c qdp-log-format.c -o "$output_dir/fmt.o"
cc $cflags -c screen-dump.c -o "$output_dir/dump.o"
cc $cflags -c panel-owner.c -o "$output_dir/owner.o"
cc -pthread ${EXTRA_CFLAGS:-} -Wl,--gc-sections -Wl,--wrap=fopen -o "$output_dir/display-verb-test" \
  "$output_dir/host.o" "$output_dir/kpt.o" "$output_dir/dbus.o" "$output_dir/async.o" "$output_dir/fmt.o" \
  "$output_dir/dump.o" "$output_dir/owner.o" $(pkg-config --libs gio-unix-2.0 glib-2.0 libdrm) \
  -lm -ldl -L"$vfu_prefix/lib" -lvfio-user -Wl,-rpath,"$vfu_prefix/lib"
timeout --signal=TERM --kill-after=3s 60s "$output_dir/display-verb-test"
