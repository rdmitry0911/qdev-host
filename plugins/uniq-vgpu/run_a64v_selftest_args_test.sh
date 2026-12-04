#!/bin/bash
# Exercise the selftest argument path with no plugin or backend to load.
set -euo pipefail

if [[ $# != 2 ]]; then
    printf 'usage: %s LEGACY_HEADER_SELFTEST G2_HEADER_SELFTEST\n' "$0" >&2
    exit 2
fi

scratch=$(mktemp -d)
trap 'rmdir -- "$scratch"' EXIT
plugin=$scratch/nonexistent-plugin.so
missing='selftest: --a64v-reload requires a GOLDEN library path'
unsupported='selftest: --a64v-reload requires the QMetal ARM64-G2 verdict headers'
load_failure="FAIL dlopen $plugin"
failures=0

expect() {
    local name=$1 binary=$2 expected_status=$3 expected_output=$4
    local status=0 output
    shift 4
    output=$(timeout --signal=TERM --kill-after=1s 5s "$binary" "$plugin" "$@" 2>&1) || status=$?
    if [[ $status == "$expected_status" && $output == "$expected_output"* ]]; then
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

printf 'A64V argument checks: %s/7 passed\n' "$((7 - failures))"
(( failures == 0 ))
