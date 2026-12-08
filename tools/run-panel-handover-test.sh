#!/bin/bash
# PANEL-HANDOVER-01 across processes: the production qdev-host.c (kms start-up, control "panel" verbs, display-owner,
# clean exit) and panel-owner.c in forked instances, kms-sink.c with the DRM doubles and the shared DRM-master model of
# tools/kms-panel-test.c (-DKPT_LIB), moved by the qdev-panelctl binary (built first).
set -euo pipefail
vfu_prefix=${VFU_PREFIX:-$PWD/build/vfu}
output_dir=${OUTPUT_DIR:-}   # default: a private directory, removed at exit (concurrent runs never share one)
[ -n "$output_dir" ] || { output_dir=$(mktemp -d /tmp/panel-handover-out.XXXXXX); trap 'rm -rf -- "${output_dir:?}"' EXIT; }
mkdir -p "$output_dir"
cflags="-std=gnu11 -O1 -g -Wall -Wno-unused-parameter -ffunction-sections -fdata-sections -pthread -I. ${EXTRA_CFLAGS:-}"
cc $cflags -o "$output_dir/qdev-panelctl" tools/qdev-panelctl.c panel-owner.c
cc $cflags -I"$vfu_prefix/include/vfio-user" $(pkg-config --cflags gio-unix-2.0 glib-2.0 libdrm) \
  -c tools/panel-handover-test.c -o "$output_dir/host.o"
cc $cflags -DKPT_LIB $(pkg-config --cflags glib-2.0 libdrm) -c tools/kms-panel-test.c -o "$output_dir/kpt.o"
cc $cflags $(pkg-config --cflags gio-unix-2.0 glib-2.0) -c dbus/dbus-display1.c -o "$output_dir/dbus.o"
cc $cflags $(pkg-config --cflags glib-2.0) -c qdp-host-async.c -o "$output_dir/async.o"
cc $cflags -c qdp-log-format.c -o "$output_dir/fmt.o"
cc $cflags -c screen-dump.c -o "$output_dir/dump.o"
cc $cflags -c panel-owner.c -o "$output_dir/owner.o"
# R9 (PH-64): --wrap of send, read, panel_owner_write_within and panel_owner_clear_if_within - pass-through, with the
# test-only order markers of PH-64's instances (panel-handover-test.c mark_ev); --wrap=send is also L118 PH-63j/k's gate
# (one instance's "panel take notify" held after it was sent; every other send unchanged)
cc -pthread ${EXTRA_CFLAGS:-} -Wl,--gc-sections -Wl,--wrap=fopen -Wl,--wrap=pthread_create -Wl,--wrap=send \
  -Wl,--wrap=read -Wl,--wrap=panel_owner_write_within -Wl,--wrap=panel_owner_clear_if_within \
  -o "$output_dir/panel-handover-test" \
  "$output_dir/host.o" "$output_dir/kpt.o" "$output_dir/dbus.o" "$output_dir/async.o" "$output_dir/fmt.o" \
  "$output_dir/dump.o" "$output_dir/owner.o" $(pkg-config --libs gio-unix-2.0 glib-2.0 libdrm) -lm -ldl \
  -L"$vfu_prefix/lib" -lvfio-user -Wl,-rpath,"$vfu_prefix/lib"
# L124 QDEVHOST-PANEL-BAR0-01 (PH-32..37): a guest on an instance's BAR0 - tools/vfu-test-client and the test-v2 plugin
cc $cflags -I"$vfu_prefix/include/vfio-user" -o "$output_dir/vfu-test-client" tools/vfu-test-client.c -lpthread
cc $cflags -fPIC -shared -I"$vfu_prefix/include/vfio-user" -o "$output_dir/test-v2.so" plugins/test-v2/test-v2.c \
  -L"$vfu_prefix/lib" -lvfio-user -Wl,-rpath,"$vfu_prefix/lib" -lpthread
# the safety ceiling (not a target): 120 s until PH-63d..h (D-PANEL-REOFFER R2) added their bounded re-offer cases
/usr/bin/time -p timeout --signal=TERM --kill-after=3s 240s "$output_dir/panel-handover-test" "$output_dir/qdev-panelctl" \
  "$output_dir/vfu-test-client" "$output_dir/test-v2.so"
