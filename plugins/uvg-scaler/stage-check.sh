#!/bin/bash
# stage-check.sh STAGE [SYSROOT] - the package-layout gate of the qdev/ tree in STAGE (rework of audit decision
# 20261219T110736Z finding 4: the arm64 combined layout had no qdev/lib/libvfio-user.so.0).
#
# For every ELF under STAGE/qdev (qdev-host, qdev/plugins/*.so, qdev/lib/*):
#   G-RUNPATH  every RUNPATH entry is $ORIGIN-relative (no build directory), and no DT_RPATH;
#   G-NEEDED   every DT_NEEDED resolves: through the ELF's own RUNPATH ($ORIGIN expanded) inside STAGE, or else from
#              the target's system library directories under SYSROOT (default /: a native stage).  The private
#              libraries in PRIVATE (default libvfio-user.so.0: the vendored, patched copy; an upstream one does not
#              work) must resolve inside STAGE, never from the system;
#   G-LOADER   (LOADER given) the target's dynamic loader lists the ELF with no "not found", and each PRIVATE library
#              it maps is the one under STAGE.  LOADER is a command prefix, e.g.
#                native:  /lib64/ld-linux-x86-64.so.2
#                aarch64: "qemu-aarch64 -L SYSROOT SYSROOT/lib/ld-linux-aarch64.so.1"
# READELF (default llvm-readelf-20) reads both machines.  Exit 0 when every gate passes.
# SPDX-License-Identifier: LicenseRef-osxpve-binary
set -u
stage=${1:?usage: stage-check.sh STAGE [SYSROOT]}
sysroot=${2:-/}
sysroot=${sysroot%/}   # "" for /
readelf=${READELF:-llvm-readelf-20}
private=${PRIVATE:-libvfio-user.so.0}
loader=${LOADER:-}
stage=$(cd "$stage" && pwd) || exit 1
fail=0
note() { printf '%s\n' "$*"; }
bad() { printf 'GATE FAIL: %s\n' "$*"; fail=1; }

is_elf() { [ -f "$1" ] && [ "$(head -c 4 "$1" | od -An -tx1 | tr -d ' ')" = 7f454c46 ]; }
triplet() {
    case "$($readelf -h "$1" | sed -n 's/^ *Machine: *//p')" in
        AArch64) echo aarch64-linux-gnu ;;
        *X86-64*|*x86-64*|"Advanced Micro Devices X86-64") echo x86_64-linux-gnu ;;
        *) echo unknown ;;
    esac
}
runpath() { $readelf -d "$1" | sed -n 's/.*(RUNPATH).*\[\(.*\)\]/\1/p'; }
needed() { $readelf -d "$1" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p'; }

mapfile -t elves < <(find "$stage/qdev" -type f | sort | while read -r f; do is_elf "$f" && echo "$f"; done)
[ ${#elves[@]} -gt 0 ] || { bad "no ELF under $stage/qdev"; exit 1; }
for f in "${elves[@]}"; do
    rel=${f#"$stage"/}
    rp=$(runpath "$f")
    if $readelf -d "$f" | grep -q '(RPATH)'; then bad "$rel: DT_RPATH present"; fi
    for e in ${rp//:/ }; do
        case "$e" in '$ORIGIN'*) ;; *) bad "$rel: RUNPATH entry '$e' is not \$ORIGIN-relative" ;; esac
    done
    tri=$(triplet "$f")
    origin=$(dirname "$f")
    for lib in $(needed "$f"); do
        where=""
        for e in ${rp//:/ }; do
            d=${e//\$ORIGIN/$origin}
            if [ -e "$d/$lib" ]; then where="stage:$(realpath -m --relative-to="$stage" "$d/$lib")"; break; fi
        done
        if [ -z "$where" ]; then
            case " $private " in
                *" $lib "*) bad "$rel: private $lib does not resolve inside the stage (RUNPATH '${rp}')"; continue ;;
            esac
            for d in "$sysroot/lib/$tri" "$sysroot/usr/lib/$tri" "$sysroot/lib" "$sysroot/usr/lib"; do
                if [ -e "$d/$lib" ]; then where="system:${d#"$sysroot"}/$lib"; break; fi
            done
        fi
        if [ -z "$where" ]; then bad "$rel: NEEDED $lib not found (RUNPATH '${rp}', system ${sysroot:-/} $tri)"; continue; fi
        note "G-NEEDED $rel: $lib -> $where"
    done
    if [ -n "$loader" ]; then
        out=$($loader --list "$f" 2>&1)
        lrc=$?
        if [ $lrc -ne 0 ] || printf '%s\n' "$out" | grep -q 'not found\|cannot open'; then
            why=$(printf '%s\n' "$out" | grep 'not found\|cannot open\|error' | tr -s ' \t' ' ' | tr '\n' ';')
            bad "$rel: the loader (rc $lrc) reports: $why"
        fi
        for lib in $private; do
            needed "$f" | grep -qx "$lib" || continue
            got=$(printf '%s\n' "$out" | sed -n "s/^[[:space:]]*$lib => \([^ ]*\).*/\1/p" | head -1)
            case "$(realpath -m "$got" 2>/dev/null)" in
                "$stage"/*) note "G-LOADER $rel: $lib => ${got}" ;;
                *) bad "$rel: the loader maps $lib from '${got:-nowhere}', not from the stage" ;;
            esac
        done
        [ $fail -ne 0 ] || note "G-LOADER $rel: $(printf '%s\n' "$out" | grep -c '=>') libraries listed, none not found"
    fi
done
if [ $fail -eq 0 ]; then
    note "GATE PASS: ${#elves[@]} ELF(s) under $stage/qdev: RUNPATH \$ORIGIN-only, every NEEDED resolved, private" \
         "($private) from the stage${loader:+, loader-listed}"
fi
exit $fail
