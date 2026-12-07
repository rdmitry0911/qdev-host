#!/bin/bash
# KMS-ZC-CACHE-01 (lane L123) against production kms-sink.c and the established DRM doubles.
set -euo pipefail
output_dir=${OUTPUT_DIR:-/tmp/kms-zc-cache-receipt}
mkdir -p "$output_dir"
tools/kms-zc-derive-doubles.sh tools/kms-cursor-test.c "$output_dir/kct-l19.c"
cc -O2 -g -Wall -Wno-unused-parameter -I. -Itools -I"$output_dir" \
  $(pkg-config --cflags glib-2.0 libdrm) -o "$output_dir/kms-zc-cache-test" \
  tools/kms-zc-cache-test.c screen-dump.c $(pkg-config --libs glib-2.0 libdrm) -pthread -Wl,--wrap=fopen
/usr/bin/time -p timeout --signal=TERM --kill-after=3s 15s "$output_dir/kms-zc-cache-test"
