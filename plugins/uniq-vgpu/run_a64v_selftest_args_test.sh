#!/bin/bash
# Exercise selftest argument validation and the required plugin API without a backend.
set -euo pipefail

if [[ $# != 2 ]]; then
    printf 'usage: %s LEGACY_HEADER_SELFTEST G2_HEADER_SELFTEST\n' "$0" >&2
    exit 2
fi

scratch=$(mktemp -d)
trap 'rm -f -- "$scratch"/plugin-*.so "$scratch/plugin.c"; rmdir -- "$scratch"' EXIT
repo=$(cd -- "$(dirname -- "$0")/../.." && pwd)
plugin=$scratch/nonexistent-plugin.so
missing='selftest: --a64v-reload requires a GOLDEN library path'
unsupported='selftest: --a64v-reload requires the QMetal ARM64-G2 verdict headers'
api_required='selftest: --a64v-reload requires plugin ABI 4 with reload and backend_report'
load_failure="FAIL dlopen $plugin"
failures=0

expect() {
    local name=$1 binary=$2 expected_status=$3 expected_output=$4
    local status=0 output
    shift 4
    output=$(timeout --signal=TERM --kill-after=1s 5s "$binary" "$plugin" "$@" 2>&1) || status=$?
    if [[ $status == "$expected_status" && $output == *"$expected_output"* ]]; then
        printf 'PASS %s\n' "$name"
    else
        printf 'FAIL %s: expected exit %s and %s; got exit %s and %s\n' \
            "$name" "$expected_status" "$expected_output" "$status" "$output"
        failures=$((failures + 1))
    fi
}

expect 'legacy headers reject explicit A64V mode' "$1" 1 "$unsupported" --a64v-reload "$scratch/golden.so"
expect 'legacy headers reject missing GOLDEN' "$1" 2 "$missing" --a64v-reload
expect 'G2 headers reject missing GOLDEN' "$2" 2 "$missing" --a64v-reload
expect 'G2 headers reject an empty GOLDEN path' "$2" 2 "$missing" --a64v-reload ''
expect 'G2 headers do not consume the next option as GOLDEN' "$2" 2 "$missing" --a64v-reload --display-ppi 72
expect 'legacy headers preserve ordinary entry' "$1" 1 "$load_failure"
expect 'G2 headers admit a complete A64V request' "$2" 1 "$load_failure" --a64v-reload "$scratch/golden.so"

cat > "$scratch/plugin.c" <<'EOF'
#include "qdp.h"

static const qdp_device_ops incomplete = {
    .abi_version = TEST_ABI,
    .name = "uniq-vgpu",
};

const qdp_device_ops *qdp_plugin_v1(void)
{
    return &incomplete;
}
EOF

for abi in 3 4; do
    plugin=$scratch/plugin-$abi.so
    "${CC:-cc}" -shared -fPIC -I"$repo" -I"$repo/third_party/libvfio-user/include" \
        -DTEST_ABI="$abi" -o "$plugin" "$scratch/plugin.c"
    expect "G2 headers reject ABI $abi without reload callbacks" "$2" 1 "$api_required" \
        --a64v-reload "$scratch/golden.so"
done

printf 'A64V entry checks: %s/9 passed\n' "$((9 - failures))"
(( failures == 0 ))
