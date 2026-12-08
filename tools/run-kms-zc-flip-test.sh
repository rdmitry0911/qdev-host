#!/bin/bash
# KMS-ZC-FLIP-01 against production kms-sink.c and the established DRM doubles.
set -euo pipefail
output_dir=${OUTPUT_DIR:-}   # default: a private directory, removed at exit (concurrent runs never share one)
[ -n "$output_dir" ] || { output_dir=$(mktemp -d /tmp/kms-zc-flip.XXXXXX); trap 'rm -rf -- "${output_dir:?}"' EXIT; }
mkdir -p "$output_dir"
tools/kms-zc-derive-doubles.sh tools/kms-cursor-test.c "$output_dir/kct-l19.c"
cc -O2 -g -Wall -Wno-unused-parameter -I. -Itools -I"$output_dir" \
  $(pkg-config --cflags glib-2.0 libdrm) -o "$output_dir/kms-zc-test" \
  tools/kms-zc-flip-test.c screen-dump.c $(pkg-config --libs glib-2.0 libdrm) -pthread -Wl,--wrap=fopen
/usr/bin/time -p timeout --signal=TERM --kill-after=3s 15s "$output_dir/kms-zc-test"
