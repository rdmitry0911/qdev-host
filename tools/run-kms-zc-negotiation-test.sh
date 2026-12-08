#!/bin/bash
# KMS-ZC-FLIP-01 revision 2: production qdev-host zero-copy negotiation, KMS allow-switch double.
set -euo pipefail
vfu_prefix=${VFU_PREFIX:-/srv/project/apple-virgl-wt-cursor-frame0/evidence/runs/main-v83-prep/qdev-build/src/build/vfu}
output_dir=${OUTPUT_DIR:-}   # default: a private directory, removed at exit (concurrent runs never share one)
[ -n "$output_dir" ] || { output_dir=$(mktemp -d /tmp/kms-zc-negotiation.XXXXXX); trap 'rm -rf -- "${output_dir:?}"' EXIT; }
mkdir -p "$output_dir"
cc -std=gnu11 -O1 -g -Wall -Wno-unused-parameter -ffunction-sections -fdata-sections -pthread \
  -I. -I"$vfu_prefix/include/vfio-user" $(pkg-config --cflags gio-unix-2.0 glib-2.0 libdrm) \
  -c tools/kms-zc-negotiation-test.c -o "$output_dir/test.o"
cc -std=gnu11 -O1 -g -Wall -Wno-unused-parameter -ffunction-sections -fdata-sections -pthread \
  -I. $(pkg-config --cflags gio-unix-2.0 glib-2.0) -c dbus/dbus-display1.c -o "$output_dir/dbus.o"
cc -std=gnu11 -O1 -g -Wall -Wno-unused-parameter -ffunction-sections -fdata-sections -pthread \
  -I. -c screen-dump.c -o "$output_dir/dump.o"
# qdev-host.c's other translation units: the W6 log records (async, format) and the PANEL-HANDOVER-01 owner record
for u in qdp-host-async qdp-log-format panel-owner; do
  cc -std=gnu11 -O1 -g -Wall -Wno-unused-parameter -ffunction-sections -fdata-sections -pthread \
    -I. $(pkg-config --cflags glib-2.0) -c $u.c -o "$output_dir/$u.o"
done
cc -pthread -Wl,--gc-sections -o "$output_dir/negotiation-test" "$output_dir/test.o" "$output_dir/dbus.o" \
  "$output_dir/dump.o" "$output_dir/qdp-host-async.o" "$output_dir/qdp-log-format.o" "$output_dir/panel-owner.o" \
  $(pkg-config --libs gio-unix-2.0 glib-2.0 libdrm) -ldl
/usr/bin/time -p timeout --signal=TERM --kill-after=3s 15s "$output_dir/negotiation-test"
