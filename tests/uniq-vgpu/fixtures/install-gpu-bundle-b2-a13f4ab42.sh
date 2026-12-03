#!/bin/bash
# Guest-side installer for the eee1 user-space GPU bundle UniqVGPUGL; H-SANDBOX-GPUBUNDLES option A (USER 2026-11-11
# "A сейчас", analysis/20261111-FIX-CANDIDATE-H-SANDBOX-GPUBUNDLES-A.md) with the UD-1 atomic versioned layout (UD1-W2,
# analysis/20261203-FIX-CANDIDATE-UD1-GL-LAYOUT.md section 4.2, contract UD1-GLL; tests tools/tests/test_gl_layout.c).
#
# Layout:
#   /Library/Apple/System/Library/PrivateFrameworks/UniqVGPUGL-<id>.bundle   one immutable directory per build
#        <id> = the first 16 hex of the executable's CDHash (codesign -dvvv), so the name is content-addressed
#   /Library/Apple/System/Library/PrivateFrameworks/UniqVGPUGL.bundle        the legacy (pre-UD1) directory, "legacy"
#   /Library/GPUBundles/UniqVGPUGL.bundle -> the active one                    absolute symlink, flipped atomically
#   /var/db/uniqvgpu-gl/UniqVGPUGL.state                                       PREVIOUS=<id|legacy|none> (one-flip rollback)
# Why: Metal (MetalPluginName) and libGFXShared (IOGLBundleName) resolve the bundle through libsystem_sandbox
# gpu_bundle_find_trusted ("/Library/GPUBundles/%s.bundle", stat must be a directory, else the next root), unchanged.
# The kernel resolves the link at open; vn_getpath returns the real path, which the PVGPluginFix trust gate admits only
# inside its compiled install family (gpugate_decide.h: UniqVGPUGL[-V].bundle under PrivateFrameworks) and system.sb
# admits for file-map-executable (the PrivateFrameworks subtree). The kext tests the /Library/GPUBundles path once per
# boot (vnode_lookup follows the link), unchanged. A new build is staged under a hidden name outside the family, renamed
# to its version directory complete, and only then the link is replaced by rename(2) (BSD `mv -h`): the loader never
# sees ENOENT or a partial bundle, and running processes keep the build they mapped (dyld NODELETE). Requires root and
# SIP filesystem protection relaxed (as the bundle trust already does). The sealed system volume is not touched.
#
# Run as root in the guest:
#   install-gpu-bundle.sh install  UniqVGPUGL <source .bundle dir> [sha256 of Contents/MacOS/UniqVGPUGL] [cdhash40]
#       env UNIQVGPU_GL_TRUST=<file of 40-hex cdhash lines>: when set, the build's CDHash must be listed (the trust
#       precondition of design 4.4 step 3, e.g. the host-served UQTL rows or the package floor list); otherwise
#       GPU_BUNDLE_UNTRUSTED and exit 3 with nothing changed. Re-installing the active build is a no-op.
#   install-gpu-bundle.sh activate UniqVGPUGL <id|legacy>   atomic flip to an existing version (rollback/roll-forward)
#   install-gpu-bundle.sh prune    UniqVGPUGL     remove every version except the link target and PREVIOUS
#   install-gpu-bundle.sh relocate UniqVGPUGL     move a real /Library/GPUBundles/UniqVGPUGL.bundle into the layout
#   install-gpu-bundle.sh verify   UniqVGPUGL     check the layout
#   install-gpu-bundle.sh retire   AppleVirglMetal   remove the retired MTA-01 Metal wrapper (C7, eee1-SBX-C): both the
#                                             /Library/GPUBundles entry and the /Library/Apple copy are moved to
#                                             /var/db/uniqvgpu-retired/; prints GPU_BUNDLE_RETIRED AppleVirglMetal
#   install-gpu-bundle.sh retire   AppleVirglGL      remove the GL bundle's former name (RENAME-UNIQ-VGPU, USER 2026-11-15),
#                                             the same way; prints GPU_BUNDLE_RETIRED AppleVirglGL
# `rollback` (a real directory in /Library/GPUBundles) is retired: system.sb and the trust gate refuse that layout; use
# `activate <previous>`.
# Outputs (stable; qdev-host uniq-vgpu-guest-install matches them): GPU_BUNDLE_OK <Name> <sha256> (unchanged format),
# GPU_BUNDLE_ACTIVE <Name> <id|legacy> <real path>, GPU_BUNDLE_PREVIOUS <Name> <id|legacy|none> (install/activate),
# GPU_BUNDLE_PRUNED <Name> <id|legacy>, GPU_BUNDLE_UNTRUSTED <Name> <cdhash>.
# install/activate/relocate/verify end with verify; exit status 0 only when the layout is complete.
#
# Test seam ONLY: UNIQVGPU_GUEST_TEST_ROOT prefixes every filesystem path (as in qdev-host uniq-vgpu-guest-install), so
# tools/tests/test_gl_layout.c can run this script off-guest against tool doubles. Unset in the guest.
set -eu
export LC_ALL=C
ROOT="${UNIQVGPU_GUEST_TEST_ROOT:-}"
DIR_REAL=$ROOT/Library/Apple/System/Library/PrivateFrameworks
DIR_LINK=$ROOT/Library/GPUBundles
STATE_DIR=$ROOT/var/db/uniqvgpu-gl
RETIRED_DIR=$ROOT/var/db/uniqvgpu-retired
MODE=${1:?mode}; NAME=${2:?bundle name}
case "$MODE:$NAME" in
retire:AppleVirglMetal|retire:AppleVirglGL) ;;
install:UniqVGPUGL|activate:UniqVGPUGL|prune:UniqVGPUGL|relocate:UniqVGPUGL|verify:UniqVGPUGL) ;;
rollback:UniqVGPUGL) echo "rollback is retired (a real directory in $DIR_LINK is refused by system.sb and the trust gate):" \
                          "use 'activate UniqVGPUGL <previous id|legacy>'" >&2; exit 2 ;;
*:AppleVirglMetal) echo "AppleVirglMetal is retired (C7): only 'retire AppleVirglMetal' is accepted" >&2; exit 2 ;;
*:AppleVirglGL) echo "AppleVirglGL is renamed UniqVGPUGL: only 'retire AppleVirglGL' is accepted" >&2; exit 2 ;;
*) echo "unsupported: $MODE $NAME" >&2; exit 2 ;;
esac
LEGACY=$DIR_REAL/$NAME.bundle; LINK=$DIR_LINK/$NAME.bundle; STATE=$STATE_DIR/$NAME.state
[ "$(id -u)" = 0 ] || { echo "must run as root" >&2; exit 2; }

normalize() { chown -R root:wheel "$1"; chmod -R u=rwX,go=rX "$1"; }
# V of NAME-V.bundle: [A-Za-z0-9][A-Za-z0-9._-]{0,63} without ".." (the gate's family rule; byte-exact under LC_ALL=C)
valid_v() {
    [ "${#1}" -ge 1 ] && [ "${#1}" -le 64 ] || return 1
    case "$1" in [A-Za-z0-9]*) ;; *) return 1 ;; esac
    case "$1" in *..*|*[!A-Za-z0-9._-]*) return 1 ;; esac
}
# id|legacy -> the real directory (prints it); refuses anything that is not a family member of this name
vdir() {
    if [ "$1" = legacy ]; then echo "$LEGACY"; return 0; fi
    valid_v "$1" || return 1
    echo "$DIR_REAL/$NAME-$1.bundle"
}
# a real directory of this layout -> id|legacy (prints it), or fails
vid() {
    [ "$(dirname "$1")" = "$DIR_REAL" ] || return 1
    local b; b=$(basename "$1")
    [ "$b" = "$NAME.bundle" ] && { echo legacy; return 0; }
    case "$b" in "$NAME"-*.bundle) ;; *) return 1 ;; esac
    b=${b#"$NAME"-}; b=${b%.bundle}
    valid_v "$b" && echo "$b"
}
current_id() { # the link's version, "none" without a link
    if [ -L "$LINK" ]; then vid "$(readlink "$LINK")" || echo "foreign"; elif [ -e "$LINK" ]; then echo "realdir"; else echo none; fi
}
complete() { [ -d "$1" ] && [ ! -L "$1" ] && [ -f "$1/Contents/MacOS/$NAME" ] && [ -f "$1/Contents/Info.plist" ]; }
# the executable's CDHash (40 hex = the kernel csb_cdhash the trust gate pins), read on the main executable so the
# hidden staging directory name does not matter
cdhash_of() { codesign -dvvv "$1/Contents/MacOS/$NAME" 2>&1 | sed -n 's/^CDHash=\([0-9a-f]\{40\}\)$/\1/p' | head -1; }
exe_sha() { shasum -a 256 "$1/Contents/MacOS/$NAME" | cut -d' ' -f1; }
trusted() { # cdhash -> 0 when UNIQVGPU_GL_TRUST is unset or lists it
    [ -n "${UNIQVGPU_GL_TRUST:-}" ] || return 0
    [ -f "$UNIQVGPU_GL_TRUST" ] || { echo "trust list $UNIQVGPU_GL_TRUST not found" >&2; return 1; }
    tr 'A-F' 'a-f' < "$UNIQVGPU_GL_TRUST" | grep -qx "$1"
}
# the atomic flip: a temporary link next to the final one, renamed over it (rename(2); BSD mv -h does not follow the
# old link into its target directory)
flip() {
    mkdir -p "$DIR_LINK"
    local tmp="$DIR_LINK/.$NAME.bundle.new.$$"
    rm -f "$tmp"
    ln -s "$1" "$tmp"
    mv -fh "$tmp" "$LINK"
}
set_previous() {
    mkdir -p "$STATE_DIR"
    printf 'PREVIOUS=%s\n' "$1" > "$STATE.new.$$"
    mv -f "$STATE.new.$$" "$STATE"
}
get_previous() { [ -f "$STATE" ] && sed -n 's/^PREVIOUS=\(.*\)$/\1/p' "$STATE" | head -1 || true; }
# flip to a complete version dir; record the version it replaces as PREVIOUS
activate_dir() {
    local new_dir=$1 new_id prev
    new_id=$(vid "$new_dir")
    prev=$(current_id)
    case "$prev" in realdir) echo "GPU_BUNDLE_FAIL $NAME: $LINK is a real directory; run 'relocate $NAME' first" >&2; return 1 ;;
                    foreign) prev=none ;; esac
    if [ "$prev" = "$new_id" ]; then
        echo "GPU_BUNDLE_SAME $NAME $new_id (already active; nothing changed)"
        prev=$(get_previous || true)
        echo "GPU_BUNDLE_PREVIOUS $NAME ${prev:-none}"
        return 0
    fi
    flip "$new_dir"
    set_previous "$prev"
    echo "GPU_BUNDLE_PREVIOUS $NAME $prev"
}
verify() {
    [ -L "$LINK" ] || { echo "GPU_BUNDLE_FAIL $NAME: $LINK is not a link" >&2; return 1; }
    local t id
    t=$(readlink "$LINK")
    id=$(vid "$t") || { echo "GPU_BUNDLE_FAIL $NAME: $LINK -> $t is not a version directory in $DIR_REAL" >&2; return 1; }
    complete "$t" || { echo "GPU_BUNDLE_FAIL $NAME: $t is not a complete real bundle directory" >&2; return 1; }
    [ -d "$LINK/" ] || { echo "GPU_BUNDLE_FAIL $NAME: $LINK does not resolve to a directory" >&2; return 1; }
    [ "$(stat -f %Su:%Sg "$t")" = root:wheel ] || { echo "GPU_BUNDLE_FAIL $NAME: owner" >&2; return 1; }
    codesign --verify "$t" 2>/dev/null || echo "GPU_BUNDLE_WARN $NAME: codesign --verify failed (ad-hoc/unsigned build?)"
    echo "GPU_BUNDLE_OK $NAME $(exe_sha "$t")"
    echo "GPU_BUNDLE_ACTIVE $NAME $id ${t#"$ROOT"}"
}

case "$MODE" in
install)
    SRC=${3:?source bundle}; WANT=${4:-}; WANT_CD=${5:-}
    [ -d "$SRC" ] || { echo "no source $SRC" >&2; exit 2; }
    mkdir -p "$DIR_REAL"
    STG="$DIR_REAL/.$NAME-stage-$$.bundle.staging"   # hidden and outside the install family (never loadable)
    rm -rf "$STG"
    ditto "$SRC" "$STG"; normalize "$STG"
    GOT=$(exe_sha "$STG")
    if [ -n "$WANT" ] && [ "$GOT" != "$WANT" ]; then
        echo "sha256 mismatch $GOT != $WANT" >&2; rm -rf "$STG"; exit 1
    fi
    CD=$(cdhash_of "$STG")
    [ "${#CD}" = 40 ] || { echo "GPU_BUNDLE_FAIL $NAME: no CDHash from codesign -dvvv (unsigned build?)" >&2; rm -rf "$STG"; exit 1; }
    if [ -n "$WANT_CD" ] && [ "$CD" != "$(printf '%s' "$WANT_CD" | tr 'A-F' 'a-f')" ]; then
        echo "CDHash mismatch $CD != $WANT_CD" >&2; rm -rf "$STG"; exit 1
    fi
    if ! trusted "$CD"; then
        echo "GPU_BUNDLE_UNTRUSTED $NAME $CD"
        echo "the trust list $UNIQVGPU_GL_TRUST does not admit CDHash $CD: installing it would drop GL in library-validating processes" >&2
        rm -rf "$STG"; exit 3
    fi
    ID=${CD:0:16}; FINAL=$DIR_REAL/$NAME-$ID.bundle
    if [ -e "$FINAL" ] || [ -L "$FINAL" ]; then
        # immutable: an existing version must be the same build
        complete "$FINAL" && [ "$(exe_sha "$FINAL")" = "$GOT" ] \
            || { echo "GPU_BUNDLE_FAIL $NAME: $FINAL exists but is not this build (sha $GOT)" >&2; rm -rf "$STG"; exit 1; }
        rm -rf "$STG"
    else
        mv "$STG" "$FINAL"
    fi
    activate_dir "$FINAL" ;;
activate)
    WANT_ID=${3:?id or legacy}
    D=$(vdir "$WANT_ID") || { echo "GPU_BUNDLE_FAIL $NAME: '$WANT_ID' is not a version id" >&2; exit 2; }
    complete "$D" || { echo "GPU_BUNDLE_FAIL $NAME: no complete version $WANT_ID ($D)" >&2; exit 1; }
    if [ -n "${UNIQVGPU_GL_TRUST:-}" ]; then
        CD=$(cdhash_of "$D")
        trusted "$CD" || { echo "GPU_BUNDLE_UNTRUSTED $NAME $CD"; exit 3; }
    fi
    activate_dir "$D" ;;
prune)
    CUR=$(current_id); PREV=$(get_previous || true)
    for d in "$DIR_REAL/$NAME.bundle" "$DIR_REAL/$NAME"-*.bundle "$DIR_REAL/.$NAME"-stage-*.bundle.staging; do
        [ -e "$d" ] || [ -L "$d" ] || continue
        case "$d" in *.staging)
            rm -rf "$d"; echo "GPU_BUNDLE_PRUNED_STAGING $NAME $(basename "$d")"; continue ;; esac
        i=$(vid "$d") || continue
        [ "$i" = "$CUR" ] || [ "$i" = "$PREV" ] && continue
        H=$(lsof -Fn +D "$d" 2>/dev/null | sed -n 's/^p//p' | sort -u | tr '\n' ' ' || true)
        [ -n "$H" ] && echo "GPU_BUNDLE_HOLDERS $NAME $i pids: $H(informational; their mappings stay valid)"
        rm -rf "$d"; echo "GPU_BUNDLE_PRUNED $NAME $i"
    done
    exit 0 ;;
relocate)
    if [ -L "$LINK" ]; then echo "already a link: $LINK -> $(readlink "$LINK")"
    else
        [ -d "$LINK" ] || { echo "no $LINK to relocate" >&2; exit 2; }
        [ -e "$LEGACY" ] && { echo "GPU_BUNDLE_FAIL $NAME: both $LINK and $LEGACY are real directories" >&2; exit 1; }
        mkdir -p "$DIR_REAL"; mv "$LINK" "$LEGACY"; normalize "$LEGACY"; flip "$LEGACY"
    fi ;;
verify) ;;
retire)
    mkdir -p "$RETIRED_DIR"
    for p in "$LINK" "$LEGACY"; do
        [ -e "$p" ] || [ -L "$p" ] || continue
        if [ -L "$p" ]; then rm -f "$p"; else rm -rf "$RETIRED_DIR/$NAME.bundle"; mv "$p" "$RETIRED_DIR/$NAME.bundle"; fi
    done
    [ ! -e "$LINK" ] && [ ! -L "$LINK" ] && [ ! -e "$LEGACY" ] || { echo "GPU_BUNDLE_FAIL $NAME: still present" >&2; exit 1; }
    echo "GPU_BUNDLE_RETIRED $NAME"; exit 0 ;;
*) echo "unknown mode $MODE" >&2; exit 2 ;;
esac
verify
