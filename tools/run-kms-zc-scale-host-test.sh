#!/bin/bash
# KMS-ZC-SCALE host dispatch (QMAC R2 item 1): the production qdev-host.c display dispatch in front of the production
# kms-sink.c, with the kernel model of tools/kms-zc-scale-test.c and a retain-two producer double.
set -euo pipefail
vfu_prefix=${VFU_PREFIX:-$PWD/build/vfu}
output_dir=${OUTPUT_DIR:-}   # default: a private directory, removed at exit (concurrent runs never share one)
[ -n "$output_dir" ] || { output_dir=$(mktemp -d /tmp/kms-zc-scale-host.XXXXXX); trap 'rm -rf -- "${output_dir:?}"' EXIT; }
mkdir -p "$output_dir"
cflags="-std=gnu11 -O1 -g -Wall -Wno-unused-parameter -ffunction-sections -fdata-sections -pthread -I. ${EXTRA_CFLAGS:-}"
cc $cflags -I"$vfu_prefix/include/vfio-user" $(pkg-config --cflags gio-unix-2.0 glib-2.0 libdrm) \
  -c tools/kms-zc-scale-host-test.c -o "$output_dir/host.o"
cc $cflags -DKZS_LIB $(pkg-config --cflags glib-2.0 libdrm) -c tools/kms-zc-scale-test.c -o "$output_dir/kzs.o"
cc $cflags $(pkg-config --cflags gio-unix-2.0 glib-2.0) -c dbus/dbus-display1.c -o "$output_dir/dbus.o"
cc $cflags $(pkg-config --cflags glib-2.0) -c qdp-host-async.c -o "$output_dir/async.o"
cc $cflags -c qdp-log-format.c -o "$output_dir/fmt.o"
cc $cflags -c screen-dump.c -o "$output_dir/dump.o"
cc $cflags -c panel-owner.c -o "$output_dir/owner.o"     # PANEL-HANDOVER-01: qdev-host.c's display-owner record
cc -pthread ${EXTRA_CFLAGS:-} -Wl,--gc-sections -Wl,--wrap=fopen -Wl,--wrap=memcpy -Wl,--wrap=pthread_create \
  -Wl,--wrap=kms_escalation_owed -Wl,--wrap=kms_escalate_snapshot -o "$output_dir/kms-zc-scale-host-test" \
  "$output_dir/host.o" "$output_dir/kzs.o" "$output_dir/dbus.o" "$output_dir/async.o" "$output_dir/fmt.o" \
  "$output_dir/dump.o" "$output_dir/owner.o" $(pkg-config --libs gio-unix-2.0 glib-2.0 libdrm) -lm -ldl \
  -L"$vfu_prefix/lib" -lvfio-user -Wl,-rpath,"$vfu_prefix/lib"   # only for references gc-sections keeps (sanitizer builds)
/usr/bin/time -p timeout --signal=TERM --kill-after=3s 30s "$output_dir/kms-zc-scale-host-test"
