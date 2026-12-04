#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Off-guest tests: the guest GL bundle (UniqVGPUGL.bundle) and the static desktop picture
step (manifest "wallpaper" block) in uniq-vgpu-mkbundle and uniq-vgpu-guest-install.

  python3 tests/uniq-vgpu/test_guest_gl_bundle.py

mkbundle runs as is, with IPSW pointing to an ipsw DOUBLE (`ipsw macho info --sig`, the
gen-allow.sh CDHash method). uniq-vgpu-guest-install runs as is through its test-root seam
(UNIQVGPU_GUEST_TEST_ROOT): every macOS tool it calls by absolute path resolves to a
DOUBLE under a per-test root. The doubles (kmutil, ditto, PlistBuddy, shasum,
dwarfdump, sw_vers, csrutil, chown, reboot, `id`, codesign, ioreg, ipsw,
install-gpu-bundle.sh and the wallpaper tool uniqvgpu-wallpaper.sh) are
scoped to this file: they model only the call/output contract the installer relies
on and are NOT evidence for the real macOS tools, the AuxKC, or the real GL bundle
layout; the live guest install is the gate for those. The packaged installer has the
exact pinned B2 bytes, but the test-root bash dispatches those bytes to the existing
installer double. The separate native interface test executes the actual B2 script.
The codesign and ipsw doubles
share one FAKE CodeDirectory hash (sha256 of "fake-codedirectory:" + the executable),
which is not a real CDHash.

UD1-GLL QI-GL-01..03 (analysis/20261203-FIX-CANDIDATE-UD1-GL-LAYOUT.md §4.3, §5): the
live `--gl-only` mode and `--gl-rollback`; the install-gpu-bundle.sh double models the
fixed versioned-layout interface (install/activate/prune/verify, UNIQVGPU_GL_TRUST,
GPU_BUNDLE_OK/ACTIVE/PREVIOUS lines, rollback retired).

UD1-GLL r2 (QMAC ruling 20261203T114909Z items 1-6): the packager reads the host trust file
with the companion writer's grammar (bin/uniq-vgpu-gl-trust, run here for real with the ipsw
double) and qualifies the shipped identity from the final tar; --gl-only stages the package
and reads the guest's LIVE trust (ioreg double: UniqVGPUTrustedGLBundles rows) at the
activation boundary; one locked, journaled transition with a link-observing terminal is shared
by --gl-only and --gl-rollback; --gl-rollback --dry-run changes nothing. The control for the
qualified identity is the reviewed thin GL tar with the REAL ipsw (UNIQVGPU_GL_TAR, IPSW).

Overrides (fail-before runs): UNIQVGPU_BIN_DIR = the bin/ under test;
UNIQVGPU_FIXTURE_MKBUNDLE = the mkbundle that builds the guest-install fixtures
(default: the one under test). UNIQVGPU_REF_BIN_DIR = an older bin/ whose mkbundle
output for a no-gl bundle must be byte-identical (no-gl path unchanged).
"""
import hashlib, io, json, os, re, shutil, stat, struct, subprocess, sys, tarfile, tempfile, textwrap, time

HERE = os.path.dirname(os.path.abspath(__file__))
BIN_DIR = os.environ.get("UNIQVGPU_BIN_DIR") or os.path.abspath(os.path.join(HERE, "..", "..", "bin"))
MKBUNDLE = os.path.join(BIN_DIR, "uniq-vgpu-mkbundle")
INSTALL = os.path.join(BIN_DIR, "uniq-vgpu-guest-install")
FIX_MKBUNDLE = os.environ.get("UNIQVGPU_FIXTURE_MKBUNDLE") or MKBUNDLE
REF_BIN = os.environ.get("UNIQVGPU_REF_BIN_DIR")
WRITER = os.path.join(BIN_DIR, "uniq-vgpu-gl-trust")
REAL_GL_TAR = os.environ.get("UNIQVGPU_GL_TAR") or \
    "/srv/project/apple-virgl-wt-cursor-frame0/evidence/runs/hzbp-fwdcap-20261127/bundle/UniqVGPUGL.bundle.tar"
REAL_IPSW = os.environ.get("UNIQVGPU_REAL_IPSW") or shutil.which("ipsw") or "/home/dima/bin/ipsw"
PIN = "8f1864f5bba88c957318c72577d36013c8aadfb2"   # apple-virgl gpugate_allow.h floor pin of the reviewed tar

PASS = FAIL = 0
KUUID = "429FA8C4-7FDA-3357-9681-A276EFA2B2C6"
B2_SHA256 = "90b8164f08c371d046c035c17d60a99e97038c33413086bd8d4e4215b51c81fb"
with open(os.path.join(HERE, "fixtures", "install-gpu-bundle-b2-a13f4ab42.sh")) as _f:
    REVIEWED_B2 = _f.read()
if hashlib.sha256(REVIEWED_B2.encode()).hexdigest() != B2_SHA256:
    raise RuntimeError("B2 installer fixture is not the pinned AppleVirgl a13f4ab42 artifact")


def check(name, cond, detail=""):
    global PASS, FAIL
    if cond:
        PASS += 1
        print(f"  PASS {name}")
    else:
        FAIL += 1
        print(f"  FAIL {name}  {str(detail)[-1500:]}")


def sha(data):
    return hashlib.sha256(data).hexdigest()


def sha_file(p):
    return sha(open(p, "rb").read())


def write(p, data, mode=None):
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, "wb" if isinstance(data, bytes) else "w") as f:
        f.write(data)
    if mode:
        os.chmod(p, mode)


# ------------------------------------------------------------------ fixtures
# Mach-O fixtures (owner report 2026-11-29: on a guest without Command Line Tools /usr/bin/dwarfdump is an xcrun shim, so the installer
# reads LC_UUID itself with perl). A minimal thin little-endian Mach-O: mach_header(_64) + one LC_UUID (cmd 0x1b, cmdsize 24) + padding;
# fat / fat64 = big-endian fat header + fat_arch(_64) entries + the thin slices at 4096-aligned offsets.
CPU_X86_64, CPU_ARM64 = 0x01000007, 0x0100000c


def macho_thin(uuid, cpu=CPU_X86_64, sub=3, bits=64):
    lc = struct.pack("<II", 0x1b, 24) + bytes.fromhex(uuid.replace("-", ""))
    if bits == 64:
        hdr = struct.pack("<IIIIIIII", 0xfeedfacf, cpu, sub, 0xb, 1, len(lc), 0, 0)
    else:
        hdr = struct.pack("<IIIIIII", 0xfeedface, cpu, sub, 0xb, 1, len(lc), 0)
    return hdr + lc + b"\0" * 32


def macho_fat(slices, fat64=False):
    """slices = [(cpu, sub, thin_bytes)] -> fat (0xcafebabe) or fat64 (0xcafebabf) file bytes"""
    n = len(slices); hdr = struct.pack(">II", 0xcafebabf if fat64 else 0xcafebabe, n)
    off = 4096; ents = b""; body = b""
    for cpu, sub, b in slices:
        ents += (struct.pack(">IIQQII", cpu, sub, off, len(b), 12, 0) if fat64 else struct.pack(">IIIII", cpu, sub, off, len(b), 12))
        pad = off - 4096 - len(body); body += b"\0" * pad + b; off = 4096 + len(body); off = (off + 4095) // 4096 * 4096
    head = hdr + ents
    return head + b"\0" * (4096 - len(head)) + body


def make_kext(d, binary=None):
    k = os.path.join(d, "UniqVGPU.kext")
    write(os.path.join(k, "Contents", "Info.plist"),
          "<plist><dict>\n<key>CFBundleIdentifier</key><string>dev.uniqvgpu.driver</string>\n"
          "<key>CFBundleExecutable</key><string>UniqVGPU</string>\n</dict></plist>\n")
    write(os.path.join(k, "Contents", "MacOS", "UniqVGPU"), macho_thin(KUUID) if binary is None else binary, 0o755)
    tarp = os.path.join(d, "UniqVGPU.kext.tar")
    with tarfile.open(tarp, "w") as t:
        t.add(k, arcname="UniqVGPU.kext")
    return k, tarp, sha_file(os.path.join(k, "Contents", "MacOS", "UniqVGPU"))


def macho_gl(text):
    """a thin x86_64 MH_BUNDLE header (the supported GL executable form) + text: the packager's Mach-O check passes"""
    return struct.pack("<IIIIIIII", 0xfeedfacf, CPU_X86_64, 3, 8, 0, 0, 0, 0) + text


GL_PAYLOAD = macho_gl(b" fake UniqVGPUGL proxy")


def make_gl(d, payload=GL_PAYLOAD):
    g = os.path.join(d, "UniqVGPUGL.bundle")
    write(os.path.join(g, "Contents", "Info.plist"), "<plist><dict/></plist>\n")
    write(os.path.join(g, "Contents", "_CodeSignature", "CodeResources"), "<plist/>\n")
    write(os.path.join(g, "Contents", "MacOS", "UniqVGPUGL"), payload, 0o755)
    return g, sha(payload)


def fake_cdhash(payload):
    """the FAKE CodeDirectory hash the codesign/ipsw doubles print: (full 64 hex, csb_cdhash = first 40 hex)"""
    full = sha(b"fake-codedirectory:" + payload)
    return full, full[:40]


# DOUBLE of `ipsw macho info --sig EXE` for mkbundle (gen-allow.sh method): the CDHash line format of ipsw 3.1.668
# ("\tCDHash:      <64 hex> (computed)", measured on the hzbp-fwdcap-20261127 UniqVGPUGL tar); the hash is the FAKE one.
FAKE_IPSW = r"""#!/bin/sh
# TEST DOUBLE of ipsw (tests/uniq-vgpu/test_guest_gl_bundle.py only)
[ "$1 $2 $3" = "macho info --sig" ] && [ $# -eq 4 ] || { echo "ipsw double: unsupported $*" >&2; exit 64; }
[ "${FAKE_IPSW_UNSIGNED:-0}" = 1 ] && { echo "Code Signature: none"; exit 0; }
h=$( { printf 'fake-codedirectory:'; cat "$4"; } | sha256sum | cut -d' ' -f1)
printf 'Code Directory (%s bytes)\n\tVersion:     20400\n\tCodeLimit:   0x3e7b0\n\tCDHash:      %s (computed)\n' 1234 "$h"
# FAKE_IPSW_TWO: a second code directory with another hash; FAKE_IPSW_RC: the digest printed, then a failing exit
[ "${FAKE_IPSW_TWO:-0}" = 1 ] && printf 'Code Directory (99 bytes)\n\tCDHash:      %s (computed)\n' "$(printf %s "$h" | rev)"
exit "${FAKE_IPSW_RC:-0}"
"""

# DOUBLE of apple-virgl tools/guest/install-gpu-bundle.sh, UD1-GLL interface (fixed 2026-12-03):
#   install <Name> <src> <sha256> [<cdhash40>]   -> immutable PrivateFrameworks/<Name>-<id>.bundle (id = CDHash[:16]),
#                                                  atomic flip of GPUBundles/<Name>.bundle; same active id = no-op;
#                                                  CDHash != 5th arg -> rc 1; with UNIQVGPU_GL_TRUST an unlisted CDHash
#                                                  -> "GPU_BUNDLE_UNTRUSTED <Name> <cdhash>", rc 3; nothing changed
#   activate <Name> <id|legacy>                  -> flip to an existing version (legacy = <Name>.bundle); same trust rule
#   prune <Name> / verify <Name> / retire <Name>; rollback retired (rc 2)
#   install/activate/verify print GPU_BUNDLE_OK <Name> <sha256> and GPU_BUNDLE_ACTIVE <Name> <id|legacy> <real path>;
#   install/activate also GPU_BUNDLE_PREVIOUS <Name> <id|legacy|none>; own state /var/db/uniqvgpu-gl/<Name>.state.
# Rooted at UNIQVGPU_GUEST_TEST_ROOT; CDHash = the codesign double's. FAKE_GL_FAIL=1 fails install; FAKE_GL_ACTIVE_ID
# overrides the reported ACTIVE id (postcondition test). Models the call/output contract only, not the real script.
FAKE_GL_INSTALLER = r"""#!/bin/bash
# TEST DOUBLE of install-gpu-bundle.sh (tests/uniq-vgpu/test_guest_gl_bundle.py only)
set -u
R="$UNIQVGPU_GUEST_TEST_ROOT"; MODE=${1:-}; NAME=${2:-}
echo "glinst $*" >> "$FAKE_CALLS"
[ -n "${UNIQVGPU_GL_TRUST:-}" ] && echo "glinst-trust $(tr '\n' ' ' < "$UNIQVGPU_GL_TRUST")" >> "$FAKE_CALLS"
PF=$R/Library/Apple/System/Library/PrivateFrameworks
LINK=$R/Library/GPUBundles/$NAME.bundle
STATE=$R/var/db/uniqvgpu-gl/$NAME.state
vdir() { if [ "$1" = legacy ]; then echo "$PF/$NAME.bundle"; else echo "$PF/$NAME-$1.bundle"; fi; }
cdhash() { "$R"/usr/bin/codesign -dvvv "$1" 2>&1 | sed -n 's/^CDHash=\([0-9a-f]\{40\}\)$/\1/p'; }
active() { local t b; t=$(readlink "$LINK" 2>/dev/null) || { echo none; return; }; b=$(basename "$t" .bundle)
           if [ "$b" = "$NAME" ]; then echo legacy; else echo "${b#"$NAME"-}"; fi; }
previous() { sed -n 's/^PREVIOUS=//p' "$STATE" 2>/dev/null | grep . || echo none; }
trusted() { [ -z "${UNIQVGPU_GL_TRUST:-}" ] || grep -qx "$1" "$UNIQVGPU_GL_TRUST" || { echo "GPU_BUNDLE_UNTRUSTED $NAME $1"; exit 3; }; }
report() { local d; d=$(vdir "$1")
           echo "GPU_BUNDLE_OK $NAME $(sha256sum "$d/Contents/MacOS/$NAME" | cut -d' ' -f1)"
           echo "GPU_BUNDLE_ACTIVE $NAME ${FAKE_GL_ACTIVE_ID:-$1} $d"; }
flip() { local cur; cur=$(active)
         if [ "$cur" != "$1" ]; then
             mkdir -p "$(dirname "$LINK")" "$(dirname "$STATE")"
             ln -s "$(vdir "$1")" "$LINK.new.$$"; mv -T "$LINK.new.$$" "$LINK"; echo "PREVIOUS=$cur" > "$STATE"
         fi
         # FAKE_GL_DIE_AFTER_FLIP: the wrapper dies hard right after the flip (power loss / kill -9 model)
         if [ "${FAKE_GL_DIE_AFTER_FLIP:-0}" = 1 ]; then
             # the wrapper and its command-substitution subshell: the ancestors whose script argument is the wrapper
             p=$PPID; victims=""
             while [ "${p:-1}" -gt 1 ]; do
                 a1=$(tr '\0' '\n' < /proc/$p/cmdline 2>/dev/null | sed -n 2p)
                 case "$a1" in */bin/uniq-vgpu-guest-install) victims="$victims $p" ;; *) [ -n "$victims" ] && break ;; esac
                 p=$(awk '{print $4}' /proc/$p/stat 2>/dev/null)
             done
             [ -n "$victims" ] && kill -9 $victims
         fi
         [ "${FAKE_GL_FAIL_AFTER_FLIP:-0}" = 1 ] && { echo "GPU_BUNDLE_FAIL $NAME: verify failed (double)" >&2; exit 1; }
         report "$1"; echo "GPU_BUNDLE_PREVIOUS $NAME ${FAKE_GL_REPORT_PREVIOUS:-$(previous)}"; }
case $MODE in
install)
    if [ -n "${FAKE_GL_HOLD:-}" ]; then   # overlap test: hold here (before any change) until released, at most 20 s
        : > "$FAKE_GL_HOLD.entered"; n=0
        while [ ! -e "$FAKE_GL_HOLD.release" ] && [ $n -lt 200 ]; do sleep 0.1; n=$((n + 1)); done
    fi
    [ "${FAKE_GL_FAIL:-0}" = 1 ] && { echo "sha256 mismatch (double)" >&2; exit 1; }
    cd=$(cdhash "$3"); [ -n "$cd" ] || { echo "no CDHash (double)" >&2; exit 1; }
    [ -z "${5:-}" ] || [ "$cd" = "$5" ] || { echo "CDHash $cd != $5 (double)" >&2; exit 1; }
    trusted "$cd"
    [ "$(sha256sum "$3/Contents/MacOS/$NAME" | cut -d' ' -f1)" = "$4" ] || { echo "sha256 mismatch (double)" >&2; exit 1; }
    id=${cd:0:16}; d=$(vdir "$id")
    if [ ! -d "$d" ]; then mkdir -p "$PF"; cp -a "$3" "$PF/.$NAME-$id.bundle.staging"; mv "$PF/.$NAME-$id.bundle.staging" "$d"; fi
    flip "$id" ;;
activate)
    d=$(vdir "$3"); [ -d "$d" ] || { echo "no version $3 (double)" >&2; exit 1; }
    trusted "$(cdhash "$d")"; flip "$3" ;;
prune)
    keep=$(active); prev=$(previous)
    for d in "$PF/$NAME.bundle" "$PF/$NAME"-*.bundle; do
        [ -d "$d" ] || continue; b=$(basename "$d" .bundle); id=${b#"$NAME"}; id=${id#-}; id=${id:-legacy}
        [ "$id" = "$keep" ] || [ "$id" = "$prev" ] || { rm -rf "$d"; echo "GPU_BUNDLE_PRUNED $NAME $id"; }
    done ;;
verify)
    cur=$(active); [ "$cur" != none ] || exit 1; report "$cur" ;;
rollback)
    echo "rollback is retired (double)" >&2; exit 2 ;;
retire)
    REAL=$PF/$NAME.bundle
    mkdir -p "$R/var/db/uniqvgpu-retired"
    for p in "$LINK" "$REAL"; do
        if [ -L "$p" ]; then rm -f "$p"
        elif [ -e "$p" ]; then rm -rf "$R/var/db/uniqvgpu-retired/$NAME.bundle"; mv "$p" "$R/var/db/uniqvgpu-retired/$NAME.bundle"; fi
    done
    echo "GPU_BUNDLE_RETIRED $NAME" ;;
*) exit 2 ;;
esac
"""

# DOUBLE of apple-virgl tools/guest/uniqvgpu-wallpaper.sh: its argument/output contract
# (apply PICTURE -> copies itself to the support dir, WALLPAPER_APPLY_OK; revert ->
# WALLPAPER_REVERT_OK, support dir removed), rooted at UNIQVGPU_GUEST_TEST_ROOT. The real
# tool has its own test (apple-virgl tools/tests/run_uniqvgpu_wallpaper_tests.sh).
FAKE_WP_TOOL = textwrap.dedent("""\
    #!/bin/bash
    # TEST DOUBLE of uniqvgpu-wallpaper.sh (tests/uniq-vgpu/test_guest_gl_bundle.py only)
    R="$UNIQVGPU_GUEST_TEST_ROOT"; SUP="$R/Library/Application Support/UniqVGPU/wallpaper"
    echo "wp $*" >> "$FAKE_CALLS"
    case $1 in
    apply)
        mkdir -p "$SUP"; cp "$0" "$SUP/uniqvgpu-wallpaper.sh"
        [ "${FAKE_WP_FAIL:-0}" = 1 ] && { echo "WALLPAPER_USER devops FAIL WALLPAPER_FAIL double"; echo "WALLPAPER_APPLY_FAIL picture=$2"; exit 1; }
        echo "WALLPAPER_USER devops live WALLPAPER_SET_OK 0=$2"; echo "WALLPAPER_APPLY_OK picture=$2" ;;
    revert) rm -rf "$SUP"; echo "WALLPAPER_REVERT_OK" ;;
    *) exit 2 ;;
    esac
""")
FAKE_WP_SETTER = "// TEST DOUBLE of uniqvgpu-wallpaper-set.js\n"
PIC = "/System/Library/Desktop Pictures/iMac Blue.heic"

# macOS tool doubles (paths relative to the test root)
DOUBLES = {
    "usr/bin/kmutil": """#!/bin/sh
echo "kmutil $1" >> "$FAKE_CALLS"
cmd=$1; shift
aux=""; kexts=""
while [ $# -gt 0 ]; do case "$1" in -A) aux=$2; shift ;; -p) kexts="$kexts $2"; shift ;; esac; shift; done
case "$cmd" in
  create)  mkdir -p "$(dirname "$aux")"; : > "$aux"
           for k in $kexts; do echo "dev.uniqvgpu.driver $(basename "$k") (FAKE)" >> "$aux"; done ;;
  inspect) cat "$aux" 2>/dev/null ;;
esac
exit 0
""",
    "usr/bin/ditto": """#!/bin/sh
echo "ditto $*" >> "$FAKE_CALLS"
mkdir -p "$(dirname "$2")"
if [ -d "$2" ]; then cp -a "$1"/. "$2"/; else cp -a "$1" "$2"; fi
""",
    "usr/bin/shasum": """#!/bin/sh
shift 2; sha256sum "$@"
""",
    "usr/bin/dwarfdump": """#!/bin/sh
echo "UUID: ${FAKE_UUID:-429FA8C4-7FDA-3357-9681-A276EFA2B2C6} (x86_64) $2"
""",
    "usr/bin/sw_vers": """#!/bin/sh
case "$1" in -buildVersion) echo 25C56 ;; *) echo 26.2 ;; esac
""",
    "usr/bin/csrutil": """#!/bin/sh
echo "System Integrity Protection status: disabled."
""",
    "usr/libexec/PlistBuddy": """#!/bin/sh
key=${2#Print :}
sed -n "s:.*<key>$key</key><string>\\([^<]*\\)</string>.*:\\1:p" "$3"
""",
    "usr/sbin/chown": "#!/bin/sh\nexit 0\n",
    "sbin/reboot": "#!/bin/sh\necho REBOOT >> \"$FAKE_CALLS\"\n",
    "pathbin/id": "#!/bin/sh\necho 0\n",
    # codesign -dvvv PATH (a bundle dir -> its Contents/MacOS executable, or a file): the signing summary on STDERR, as
    # codesign prints it, with CandidateCDHash lines before the CDHash=<40 hex> line; the hash is the FAKE one.
    "usr/bin/codesign": r"""#!/bin/sh
echo "codesign $*" >> "$FAKE_CALLS"
for p; do :; done
exe=$p
if [ -d "$p" ]; then for f in "$p"/Contents/MacOS/*; do exe=$f; break; done; fi
[ -f "$exe" ] || { echo "$p: No such file or directory" >&2; exit 1; }
[ "${FAKE_CODESIGN_UNSIGNED:-0}" = 1 ] && { echo "$p: code object is not signed at all" >&2; exit 1; }
h=$( { printf 'fake-codedirectory:'; cat "$exe"; } | sha256sum | cut -d' ' -f1); c=$(printf %s "$h" | cut -c1-40)
{ echo "Executable=$exe"; echo "Identifier=dev.uniqvgpu.UniqVGPUGL"; echo "Format=bundle with Mach-O thin (x86_64)"
  echo "CodeDirectory v=20400 size=1234 flags=0x2(adhoc) hashes=30+3 location=embedded"; echo "Hash type=sha256 size=32"
  echo "CandidateCDHash sha256=$c"; echo "CandidateCDHashFull sha256=$h"; echo "Hash choices=sha256"; echo "CDHash=$c"
  echo "Signature=adhoc"; echo "TeamIdentifier=not set"; } >&2
exit "${FAKE_CODESIGN_RC:-0}"
""",
    # ioreg -l -w0: the UniqVGPUAccelerator entry; IOGLBundleName = $FAKE_IOREG_GL (default UniqVGPUGL; empty = not
    # published this boot, as AppleVirgl.cpp:13120-13136 leaves it when the bundle dir was absent at accelerator start)
    # UD1 CH-1 live trust on the UniqVGPU service: "UniqVGPUTrustedGLBundles" = <$FAKE_IOREG_TRUST> (24-byte rows:
    # cdhash[20] + flags LE u32, as ioreg prints OSData) and "UniqVGPUTrustGeneration" = $FAKE_IOREG_TRUSTGEN; unset =
    # not published (a kext without the host channel). FAKE_IOREG_HOOK runs a command (a change of the source after
    # qualification: ioreg runs after the staging).
    "usr/sbin/ioreg": r"""#!/bin/sh
echo "ioreg $*" >> "$FAKE_CALLS"
[ -n "${FAKE_IOREG_HOOK:-}" ] && sh -c "$FAKE_IOREG_HOOK"
if [ -n "${FAKE_IOREG_TRUST+x}" ]; then
  echo '  | +-o UniqVGPU  <class UniqVGPU, id 0x100000aaa, registered, matched, active, busy 0 (0 ms), retain 20>'
  echo '  |   {'
  echo "  |     \"UniqVGPUTrustedGLBundles\" = <$FAKE_IOREG_TRUST>"
  [ -n "${FAKE_IOREG_TRUSTGEN-1}" ] && echo "  |     \"UniqVGPUTrustGeneration\" = ${FAKE_IOREG_TRUSTGEN-1}"
  echo '  |   }'
fi
n=${FAKE_IOREG_GL-UniqVGPUGL}
echo '+-o Root  <class IORegistryEntry, id 0x100000100, retain 9>'
echo '  | +-o UniqVGPUAccelerator  <class UniqVGPUAccelerator, id 0x100000abc, registered, matched, active, busy 0 (0 ms), retain 12>'
echo '  |   {'
[ -n "$n" ] && echo "  |     \"IOGLBundleName\" = \"$n\""
echo '  |     "IOClass" = "UniqVGPUAccelerator"'
echo '  |   }'
""",
}
REAL_LINKS = {"usr/bin/mktemp": "mktemp", "usr/bin/tar": "tar", "usr/bin/find": "find",
              "bin/cp": "cp", "bin/mv": "mv", "bin/bash": "bash", "usr/bin/perl": "perl"}
# /usr/bin/dwarfdump on a guest without Command Line Tools (an xcrun shim): every run fails, --version included
XCRUN_STUB = """#!/bin/sh
echo "xcrun: error: invalid active developer path (/Library/Developer/CommandLineTools), missing xcrun at: /Library/Developer/CommandLineTools/usr/bin/xcrun" >&2
echo "No developer tools were found, requesting install." >&2
exit 1
"""
# a PATH without python3 (for the fail-closed gl-block read)
MIN_PATH_TOOLS = ["awk", "sed", "grep", "head", "mkdir", "rm", "ln", "readlink", "basename", "dirname",
                  "date", "cat", "tr", "ls", "sha256sum", "cut", "cp", "mv", "sh", "bash", "rmdir"]


def make_root(tmp, tag):
    r = os.path.join(tmp, "root-" + tag)
    for rel, body in DOUBLES.items():
        write(os.path.join(r, rel), body, 0o755)
    for rel, tool in REAL_LINKS.items():
        os.makedirs(os.path.dirname(os.path.join(r, rel)), exist_ok=True)
        os.symlink(shutil.which(tool), os.path.join(r, rel))
    # The wrapper verifies real B2 bytes. Only this rooted bash boundary swaps
    # execution for the scoped double used by these behavioral fixtures.
    write(os.path.join(r, "pathbin", "gl-installer-double"), FAKE_GL_INSTALLER, 0o755)
    os.unlink(os.path.join(r, "bin", "bash"))
    write(os.path.join(r, "bin", "bash"), f'''#!/bin/sh
if [ "$#" -gt 0 ] && [ -f "$1" ] && [ "$(sha256sum "$1" | cut -d' ' -f1)" = "{B2_SHA256}" ]; then
  shift; exec /bin/bash "$UNIQVGPU_GUEST_TEST_ROOT/pathbin/gl-installer-double" "$@"
fi
exec /bin/bash "$@"
''', 0o755)
    for d in ("Library/Extensions", "Library/KernelCollections", "tmp", "var/db"):
        os.makedirs(os.path.join(r, d), exist_ok=True)
    for kc in ("BootKernelExtensions.kc", "SystemKernelExtensions.kc"):
        write(os.path.join(r, "System/Library/KernelCollections", kc), "fake kc\n")
    mp = os.path.join(r, "minpath")
    os.makedirs(mp)
    os.symlink(os.path.join(r, "pathbin", "id"), os.path.join(mp, "id"))
    for t in MIN_PATH_TOOLS:
        os.symlink(shutil.which(t), os.path.join(mp, t))
    return r


# The manifest-reader doubles (owner report 2026-11-28: a guest without Command Line Tools has /usr/bin/python3 = the xcode-select
# stub). XCODE_STUB_PY behaves like that stub: it exists on PATH and fails. PLUTIL_DOUBLE reproduces what /usr/bin/plutil did on a
# 25C56 guest (warm-hzmain, measured 2026-11-29 on the v80 manifest): `-type K` prints dictionary / array / string; `-extract K raw -o -`
# prints a string as is and an array's ELEMENT COUNT (2 for kext.validated_builds); `K.<i>` indexes an array; a missing key path prints
# "Could not extract value ..." on stderr with rc 1. It is a boundary double, not macOS: the guest witness is the real-plutil evidence.
XCODE_STUB_PY = """#!/bin/sh
echo "xcode-select: note: No developer tools were found, requesting install." >&2
echo "If developer tools are located at a non-default location on disk, use sudo xcode-select --switch path." >&2
exit 1
"""
PLUTIL_DOUBLE = """#!%s
import json, os, sys
a = sys.argv[1:]
open(os.environ["FAKE_CALLS"], "a").write("plutil " + " ".join(a[:3]) + "\\n")
def get(m, kp):
    for part in kp.split("."):
        m = m[int(part)] if isinstance(m, list) else m[part]
    return m
try:
    if a[0] == "-type" and len(a) == 3:
        v = get(json.load(open(a[2])), a[1])
        print({dict: "dictionary", list: "array", str: "string", bool: "bool", int: "integer", float: "float"}[type(v)]); sys.exit(0)
    if a[0] == "-extract" and a[2:5] == ["raw", "-o", "-"] and len(a) == 6:
        v = get(json.load(open(a[5])), a[1])
        print(len(v) if isinstance(v, (list, dict)) else v); sys.exit(0)
except (KeyError, IndexError, ValueError, TypeError):
    sys.stderr.write("%%s: Could not extract value, error: No value at that key path or invalid key path: %%s\\n" %% (a[-1], a[1])); sys.exit(1)
sys.stderr.write("plutil double: unsupported " + " ".join(a) + "\\n"); sys.exit(64)
""" % sys.executable


def add_reader_doubles(root, plutil=True):
    """xcode-select python3 stub in root/stubpy (put first on PATH); plutil double at root/usr/bin/plutil (the installer's ROOT path)."""
    write(os.path.join(root, "stubpy", "python3"), XCODE_STUB_PY, 0o755)
    if plutil:
        write(os.path.join(root, "usr/bin/plutil"), PLUTIL_DOUBLE, 0o755)
    elif os.path.exists(os.path.join(root, "usr/bin/plutil")):
        os.remove(os.path.join(root, "usr/bin/plutil"))


def run_install(root, args, no_python=False, extra_env=None, stub_python=False):
    calls = os.path.join(root, "calls.log")
    env = dict(os.environ)
    path = (os.path.join(root, "minpath") if no_python
            else os.path.join(root, "pathbin") + os.pathsep + os.environ["PATH"])
    if stub_python:   # the xcode-select stub shadows every real python3
        path = os.path.join(root, "stubpy") + os.pathsep + path
    env.update({"UNIQVGPU_GUEST_TEST_ROOT": root, "FAKE_CALLS": calls, "PATH": path})
    env.update(extra_env or {})
    for k in [k for k, v in env.items() if v is None]:
        del env[k]
    p = subprocess.run(["/bin/bash", INSTALL] + args, capture_output=True, text=True, env=env)
    log = open(calls).read() if os.path.exists(calls) else ""
    return p.returncode, p.stdout + p.stderr, log


MKB_ENV = {}   # main(): IPSW = the ipsw double (every mkbundle run reads the GL CDHash with it unless env= says otherwise)


def mkb(tool, outdir, *args, env=None):
    e = dict(os.environ)
    e.update(MKB_ENV if env is None else env)
    for k in [k for k, v in e.items() if v is None]:
        del e[k]
    p = subprocess.run([sys.executable, tool, outdir] + list(args), capture_output=True, text=True, env=e)
    return p.returncode, p.stdout + p.stderr


def manifest(d):
    p = os.path.join(d, "uniq-vgpu-bundle.json")
    return json.load(open(p)) if os.path.exists(p) else {}


def edit_gl(d, resum=True, **kv):
    """set (or, with None, delete) manifest gl.<key> values; with resum the manifest's SHA256SUMS line is updated (a
    malformed manifest that is nevertheless summed: --gl-only qualifies the manifest against SHA256SUMS, r2)"""
    mp = os.path.join(d, "uniq-vgpu-bundle.json")
    m = json.load(open(mp))
    for k, v in kv.items():
        if v is None:
            m["gl"].pop(k, None)
        else:
            m["gl"][k] = v
    json.dump(m, open(mp, "w"), indent=2)
    sp = os.path.join(d, "SHA256SUMS")
    if resum and os.path.exists(sp):
        lines = open(sp).read().splitlines()
        write(sp, "".join((sha_file(mp) + "  ./uniq-vgpu-bundle.json\n") if l.endswith("  ./uniq-vgpu-bundle.json")
                          else l + "\n" for l in lines))


def read_state(p):
    """GL-live state.sh -> {KEY: value} for KEY="value" lines (read, never sourced)"""
    out = {}
    if os.path.exists(p):
        for line in open(p):
            k, eq, v = line.rstrip("\n").partition("=")
            if eq and not k.startswith("#"):
                out[k] = v.strip('"')
    return out


def sums(d):
    out = {}
    for line in open(os.path.join(d, "SHA256SUMS")):
        h, _, rel = line.rstrip("\n").partition("  ")
        out[rel] = h
    return out


def files_of(d):
    res = set()
    for root, _, fs in os.walk(d):
        for f in fs:
            if f != "SHA256SUMS":
                res.add("./" + os.path.relpath(os.path.join(root, f), d))
    return res


def main():
    tmp = tempfile.mkdtemp(prefix="uniq-vgpu-gl-test-")
    src = os.path.join(tmp, "src")
    os.makedirs(src)
    kext, ktar, ksha = make_kext(src)
    gl, glsha = make_gl(src)
    inst = os.path.join(src, "install-gpu-bundle.sh")
    write(inst, REVIEWED_B2, 0o755)
    backing = os.path.join(src, "backing_B.so")
    write(backing, b"\x7fELF fake backing")
    ipsw = os.path.join(src, "ipsw-double", "ipsw")
    write(ipsw, FAKE_IPSW, 0o755)
    MKB_ENV["IPSW"] = ipsw
    _, glcd = fake_cdhash(GL_PAYLOAD)                    # the shipped build N+1
    OLD_PAYLOAD = b"\xcf\xfa\xed\xfe OLD UniqVGPUGL build N"
    _, oldcd = fake_cdhash(OLD_PAYLOAD)                  # the installed build N
    # the host trust file = the companion writer's real output (bin/uniq-vgpu-gl-trust with the ipsw double): N+1 from
    # the GL bundle, kept rows N (gl), an AVD build (avd) and a mixed row (gl,avd) -> canonical mixed-family rows
    avdcd, mixcd = "a1" * 20, "b2" * 20
    keepf = os.path.join(src, "trust-keep.txt")
    write(keepf, f"{oldcd} gl\n{avdcd} avd\n{mixcd} gl,avd\n")
    trustf = os.path.join(src, "gl-trust.txt")
    pw = subprocess.run([sys.executable, WRITER, trustf, "--gl", gl, "--keep", keepf], capture_output=True, text=True,
                        env=dict(os.environ, IPSW=ipsw))
    check("companion writer bin/uniq-vgpu-gl-trust wrote the host trust file (mixed families)",
          pw.returncode == 0 and os.path.isfile(trustf), pw.stdout + pw.stderr)
    trust_gl_rows = sorted([oldcd, mixcd, glcd])         # its gl-family rows, in the written (sorted) row order
    trust_bare = os.path.join(src, "gl-trust-bare.txt")  # the approved bare-GL form (r1): bare = gl, either case
    write(trust_bare, f"# package trust file\n{oldcd.upper()}\n\n{glcd}\n{oldcd}\n")
    base = ["--name", "t", "--version", "1", "--envelope", "pvg-envelope-1"]
    GLARGS = ["--gl-bundle", gl, "--gl-sha", glsha, "--gl-installer", inst]

    # ================================================================ mkbundle
    print("[mkbundle: no --gl-bundle -> no gl block, SHA256SUMS over every file]")
    b0 = os.path.join(tmp, "b-nogl")
    rc, out = mkb(MKBUNDLE, b0, *base, "--backing", backing, "--kext", ktar,
                  "--kext-sha", ksha, "--kext-uuid", KUUID, "--kext-build", "25C56")
    m0 = json.load(open(os.path.join(b0, "uniq-vgpu-bundle.json"))) if rc == 0 else {}
    check("no-gl mkbundle rc 0", rc == 0, out)
    check("no-gl manifest keys unchanged",
          list(m0) == ["schema", "name", "version", "envelope", "kind", "backend_reload", "backing", "kext"], m0)
    check("no-gl SHA256SUMS covers exactly the bundle files",
          rc == 0 and set(sums(b0)) == files_of(b0)
          and all(sha_file(os.path.join(b0, r)) == h for r, h in sums(b0).items()), out)
    if REF_BIN:
        bref = os.path.join(tmp, "b-nogl-ref")
        rrc, rout = mkb(os.path.join(REF_BIN, "uniq-vgpu-mkbundle"), bref, *base, "--backing", backing,
                        "--kext", ktar, "--kext-sha", ksha, "--kext-uuid", KUUID, "--kext-build", "25C56")
        same = rrc == 0 and files_of(bref) | {"./SHA256SUMS"} == files_of(b0) | {"./SHA256SUMS"} and all(
            open(os.path.join(bref, r), "rb").read() == open(os.path.join(b0, r), "rb").read()
            for r in files_of(b0) | {"./SHA256SUMS"})
        check("no-gl bundle byte-identical to the reference (pre-change) mkbundle", same, rout)

    print("[mkbundle: --gl-bundle DIR -> gl block + gl/ payload in SHA256SUMS]")
    b1 = os.path.join(tmp, "b-gl")
    rc, out = mkb(MKBUNDLE, b1, *base, "--kext", ktar, "--kext-sha", ksha, *GLARGS, "--gl-origin", "test origin")
    m1 = json.load(open(os.path.join(b1, "uniq-vgpu-bundle.json"))) if rc == 0 else {}
    check("gl mkbundle rc 0", rc == 0, out)
    check("gl manifest block exact (gl.cdhash = ipsw CDHash first 40 hex, gl.id = its first 16; no --gl-trust -> "
          "no trusted_cdhashes)", m1.get("gl") == {
        "name": "UniqVGPUGL", "bundle": "gl/UniqVGPUGL.bundle.tar",
        "installer": "gl/install-gpu-bundle.sh", "binary_sha256": glsha, "cdhash": glcd, "id": glcd[:16],
        "origin": "test origin"}, m1)
    s1 = sums(b1) if rc == 0 else {}
    check("gl tar + installer in SHA256SUMS with correct sums",
          rc == 0 and set(s1) == files_of(b1)
          and {"./gl/UniqVGPUGL.bundle.tar", "./gl/install-gpu-bundle.sh"} <= set(s1)
          and all(sha_file(os.path.join(b1, r)) == h for r, h in s1.items()), s1)
    ok_tar = False
    if rc == 0:
        with tarfile.open(os.path.join(b1, "gl", "UniqVGPUGL.bundle.tar")) as t:
            mem = t.getmember("UniqVGPUGL.bundle/Contents/MacOS/UniqVGPUGL")
            ok_tar = (sha(t.extractfile(mem).read()) == glsha and mem.mode & 0o111
                      and all(m.uid == 0 and m.gid == 0 for m in t.getmembers()))
    check("gl tar holds UniqVGPUGL.bundle/Contents/MacOS/UniqVGPUGL (sha, exec, root:wheel)", ok_tar)
    check("gl installer copied verbatim + executable",
          rc == 0 and open(os.path.join(b1, "gl", "install-gpu-bundle.sh")).read() == REVIEWED_B2
          and os.stat(os.path.join(b1, "gl", "install-gpu-bundle.sh")).st_mode & 0o111)
    b1b = os.path.join(tmp, "b-gl-again")
    mkb(MKBUNDLE, b1b, *base, "--kext", ktar, *GLARGS)
    check("gl tar deterministic across runs", rc == 0 and os.path.exists(os.path.join(b1b, "gl", "UniqVGPUGL.bundle.tar"))
          and sha_file(os.path.join(b1, "gl", "UniqVGPUGL.bundle.tar"))
          == sha_file(os.path.join(b1b, "gl", "UniqVGPUGL.bundle.tar")))

    print("[mkbundle: --gl-bundle TAR, gates]")
    b2 = os.path.join(tmp, "b-gltar")
    rc, out = mkb(MKBUNDLE, b2, *base, "--gl-bundle", os.path.join(b1, "gl", "UniqVGPUGL.bundle.tar"),
                  "--gl-sha", glsha, "--gl-installer", inst)
    check("gl from .tar: rc 0, same gl block (sha + cdhash read from the tar member), tar copied verbatim",
          rc == 0 and json.load(open(os.path.join(b2, "uniq-vgpu-bundle.json"))).get("gl", {}).get("binary_sha256") == glsha
          and manifest(b2).get("gl", {}).get("cdhash") == glcd
          and sha_file(os.path.join(b2, "gl", "UniqVGPUGL.bundle.tar")) == sha_file(os.path.join(b1, "gl", "UniqVGPUGL.bundle.tar")), out)
    rc, out = mkb(MKBUNDLE, os.path.join(tmp, "b-badsha"), *base, "--gl-bundle", gl, "--gl-sha", "0" * 64,
                  "--gl-installer", inst)
    check("wrong --gl-sha refused", rc != 0 and "mismatch" in out
          and not os.path.exists(os.path.join(tmp, "b-badsha", "uniq-vgpu-bundle.json")), out)
    rc, out = mkb(MKBUNDLE, os.path.join(tmp, "b-nosha"), *base, "--gl-bundle", gl, "--gl-installer", inst)
    check("--gl-bundle without --gl-sha refused", rc != 0, out)
    rc, out = mkb(MKBUNDLE, os.path.join(tmp, "b-noinst"), *base, "--gl-bundle", gl, "--gl-sha", glsha)
    check("--gl-bundle without --gl-installer refused", rc != 0, out)

    # UD1-GLL §4.3: the manifest gl block carries the build's CDHash (kernel csb_cdhash = first 40 hex of the executable
    # CodeDirectory SHA-256, read like apple-virgl gpugate/gen-allow.sh: `ipsw macho info --sig`), its id (first 16 hex)
    # and the package trust list (CH-1 trust file: lines of 40-hex cdhash). No gl block without a cdhash.
    print("[mkbundle: gl.cdhash / gl.id / gl.trusted_cdhashes (UD1-GLL)]")
    NO_IPSW = {"IPSW": None, "PATH": os.path.join(src, "empty-path")}
    os.makedirs(NO_IPSW["PATH"])
    bt = os.path.join(tmp, "b-trust")
    rc, out = mkb(MKBUNDLE, bt, *base, *GLARGS, "--gl-trust", trust_bare)
    check("--gl-trust bare-GL form: trusted_cdhashes = the file's cdhashes (lower-case, file order, duplicates once; "
          "'#'/blank skipped)", rc == 0 and manifest(bt).get("gl", {}).get("trusted_cdhashes") == [oldcd, glcd]
          and manifest(bt)["gl"].get("cdhash") == glcd and manifest(bt)["gl"].get("id") == glcd[:16], out)
    rc, out = mkb(MKBUNDLE, os.path.join(tmp, "b-trust-writer"), *base, *GLARGS, "--gl-trust", trustf)
    check("--gl-trust with the companion writer's canonical mixed-family file: trusted_cdhashes = its gl-family rows "
          "(row order; the avd-only row left out)",
          rc == 0 and manifest(os.path.join(tmp, "b-trust-writer")).get("gl", {}).get("trusted_cdhashes") == trust_gl_rows,
          out)
    tr_self = os.path.join(src, "trust-without-self.txt")
    write(tr_self, oldcd + "\n")
    rc, out = mkb(MKBUNDLE, os.path.join(tmp, "b-trust-noself"), *base, *GLARGS, "--gl-trust", tr_self)
    check("--gl-trust not listing the shipped build's own cdhash refused, no manifest",
          rc != 0 and glcd in out and not manifest(os.path.join(tmp, "b-trust-noself")), out)
    tr_bad = os.path.join(src, "trust-bad.txt")
    write(tr_bad, glcd + "\n" + glcd[:39] + "\n")
    rc, out = mkb(MKBUNDLE, os.path.join(tmp, "b-trust-bad"), *base, *GLARGS, "--gl-trust", tr_bad)
    check("--gl-trust line that is not 40 hex refused (file and line named), no manifest",
          rc != 0 and "trust-bad.txt" in out and "line 2" in out and not manifest(os.path.join(tmp, "b-trust-bad")), out)
    tr_avd = os.path.join(src, "trust-avd-only.txt")
    write(tr_avd, f"{glcd} avd\n{oldcd}\n")
    rc, out = mkb(MKBUNDLE, os.path.join(tmp, "b-trust-avd"), *base, *GLARGS, "--gl-trust", tr_avd)
    check("--gl-trust listing the shipped build only with the avd family: refused (no gl-family row), no manifest",
          rc != 0 and glcd in out and not manifest(os.path.join(tmp, "b-trust-avd")), out)
    tr_vt = os.path.join(src, "trust-vt.txt")
    write(tr_vt, f"{glcd}\x0bgl\n")
    rc, out = mkb(MKBUNDLE, os.path.join(tmp, "b-trust-vt"), *base, *GLARGS, "--gl-trust", tr_vt)
    check("--gl-trust the Session refuses (VT is no separator): refused like the Session, no manifest",
          rc != 0 and not manifest(os.path.join(tmp, "b-trust-vt")), out)
    rc, out = mkb(MKBUNDLE, os.path.join(tmp, "b-cd-same"), *base, *GLARGS, "--gl-cdhash", glcd.upper())
    check("--gl-cdhash equal to the ipsw CDHash accepted (case-insensitive), recorded lower-case",
          rc == 0 and manifest(os.path.join(tmp, "b-cd-same"))["gl"].get("cdhash") == glcd, out)
    rc, out = mkb(MKBUNDLE, os.path.join(tmp, "b-cd-diff"), *base, *GLARGS, "--gl-cdhash", oldcd)
    check("--gl-cdhash different from the ipsw CDHash refused (cross-check), no manifest",
          rc != 0 and oldcd in out and glcd in out and not manifest(os.path.join(tmp, "b-cd-diff")), out)
    rc, out = mkb(MKBUNDLE, os.path.join(tmp, "b-noipsw-cd"), *base, *GLARGS, "--gl-cdhash", glcd, env=NO_IPSW)
    check("no ipsw + --gl-cdhash: recorded as given, output says it was not cross-checked",
          rc == 0 and manifest(os.path.join(tmp, "b-noipsw-cd"))["gl"].get("cdhash") == glcd
          and manifest(os.path.join(tmp, "b-noipsw-cd"))["gl"].get("id") == glcd[:16] and "not cross-checked" in out, out)
    rc, out = mkb(MKBUNDLE, os.path.join(tmp, "b-noipsw"), *base, *GLARGS, env=NO_IPSW)
    check("no ipsw and no --gl-cdhash: refused (no gl block without a cdhash), no manifest",
          rc != 0 and "cdhash" in out.lower() and not manifest(os.path.join(tmp, "b-noipsw")), out)
    rc, out = mkb(MKBUNDLE, os.path.join(tmp, "b-unsigned"), *base, *GLARGS, env=dict(MKB_ENV, FAKE_IPSW_UNSIGNED="1"))
    check("ipsw prints no CDHash (unsigned executable): refused, no manifest",
          rc != 0 and "CDHash" in out and not manifest(os.path.join(tmp, "b-unsigned")), out)
    mkbundle_identity_r2(tmp, src, base, GLARGS, gl, glsha, glcd, inst)
    rc, out = mkb(MKBUNDLE, os.path.join(tmp, "b-cd-short"), *base, *GLARGS, "--gl-cdhash", glcd[:16])
    check("--gl-cdhash that is not 40 hex refused", rc != 0 and not manifest(os.path.join(tmp, "b-cd-short")), out)
    rc, out = mkb(MKBUNDLE, os.path.join(tmp, "b-cd-nogl"), *base, "--gl-cdhash", glcd)
    check("--gl-cdhash without --gl-bundle refused", rc != 0, out)
    rc, out = mkb(MKBUNDLE, os.path.join(tmp, "b-trust-nogl"), *base, "--gl-trust", trustf)
    check("--gl-trust without --gl-bundle refused", rc != 0, out)

    print("[mkbundle: guest-only bundle, kext block carried verbatim from an older manifest]")
    oldm = os.path.join(src, "old-manifest.json")
    oldk = {"id": "dev.uniqvgpu.driver", "bundle": "UniqVGPU.kext.tar", "binary_sha256": ksha, "uuid": KUUID,
            "validated_builds": ["25C56", "25E253"], "origin": "o", "validation": {"semantics": "s", "25C56": "v"}}
    json.dump({"schema": "uniq-vgpu-bundle/1", "name": "old", "version": "0", "kext": oldk}, open(oldm, "w"))
    b3 = os.path.join(tmp, "b-guestonly")
    rc, out = mkb(MKBUNDLE, b3, "--name", "new", "--version", "1+gl", "--kext", ktar, "--kext-manifest", oldm, *GLARGS)
    m3 = json.load(open(os.path.join(b3, "uniq-vgpu-bundle.json"))) if rc == 0 else {}
    want_k = dict(oldk, bundle="kext/UniqVGPU.kext.tar")
    check("guest-only: keys schema,name,version,kext,gl (no envelope/kind)",
          list(m3) == ["schema", "name", "version", "kext", "gl"], m3 or out)
    check("guest-only: kext block verbatim (order + values; bundle path re-derived)",
          list(m3.get("kext", {}).items()) == list(want_k.items()), m3.get("kext"))
    rc, out = mkb(MKBUNDLE, os.path.join(tmp, "b-conflict"), "--name", "n", "--version", "1", "--kext", ktar,
                  "--kext-manifest", oldm, "--kext-sha", "f" * 64)
    check("--kext-manifest conflicting --kext-sha refused", rc != 0 and "conflicts" in out, out)
    rc, out = mkb(MKBUNDLE, os.path.join(tmp, "b-noenv"), "--name", "n", "--version", "1", "--backing", backing)
    check("--envelope still required with --backing", rc != 0, out)

    # ====================================================== guest-install fixtures
    print("[guest-install fixtures (built with the fixture mkbundle)]")
    fx_nogl = os.path.join(tmp, "fx-nogl")
    fx_gl = os.path.join(tmp, "fx-gl")
    r1, o1 = mkb(FIX_MKBUNDLE, fx_nogl, "--name", "n", "--version", "1", "--envelope", "e", "--kext", ktar,
                 "--kext-sha", ksha, "--kext-uuid", KUUID, "--kext-build", "25C56")
    r2, o2 = mkb(FIX_MKBUNDLE, fx_gl, "--name", "n", "--version", "1", "--envelope", "e", "--kext", ktar,
                 "--kext-sha", ksha, "--kext-uuid", KUUID, "--kext-build", "25C56", *GLARGS)
    check("fixtures built", r1 == 0 and r2 == 0, o1 + o2)

    def variant(tag, mutate):
        d = os.path.join(tmp, "fx-" + tag)
        shutil.copytree(fx_gl, d, symlinks=True)
        mutate(d)
        return d

    def set_gl_sha(d, v):
        mp = os.path.join(d, "uniq-vgpu-bundle.json")
        m = json.load(open(mp))
        m["gl"]["binary_sha256"] = v
        json.dump(m, open(mp, "w"), indent=2)

    fx_badsha = variant("badsha", lambda d: set_gl_sha(d, "e" * 64))

    def swap_tar(d):  # a different GL exe in the tar, SHA256SUMS left as built
        g2, _ = make_gl(os.path.join(d, "..", "other-gl-" + os.path.basename(d)), b"tampered")
        with tarfile.open(os.path.join(d, "gl", "UniqVGPUGL.bundle.tar"), "w") as t:
            t.add(g2, arcname="UniqVGPUGL.bundle")
    fx_badtar = variant("badtar", swap_tar)
    fx_noinst = variant("noinst", lambda d: os.remove(os.path.join(d, "gl", "install-gpu-bundle.sh")))

    # ================================================================ dry-run
    print("[guest-install --dry-run]")
    root = make_root(tmp, "dry")
    rc, out, calls = run_install(root, [fx_nogl, "--dry-run"])
    check("no-gl dry-run passes, no GL step", rc == 0 and "DRY-RUN" in out and "GL" not in out and "glinst" not in calls, out)
    rc, out, calls = run_install(root, [fx_gl, "--dry-run"])
    check("gl dry-run passes the GL STOP-IF checks",
          rc == 0 and f"OK  GL bundle UniqVGPUGL sha256 {glsha}" in out
          and "GL tar + installer match SHA256SUMS" in out, out)
    check("gl dry-run makes no change (no installer call, no GPUBundles)",
          "glinst" not in calls and not os.path.lexists(os.path.join(root, "Library/GPUBundles")), calls)
    rc, out, _ = run_install(root, [fx_badsha, "--dry-run"])
    check("gl dry-run: manifest sha != tar exe sha -> STOP-IF (rc 2)",
          rc == 2 and "STOP-IF: GL binary sha256" in out, out)
    rc, out, _ = run_install(root, [fx_badtar, "--dry-run"])
    check("gl dry-run: tar not matching SHA256SUMS -> STOP-IF (rc 2)",
          rc == 2 and "STOP-IF: gl/UniqVGPUGL.bundle.tar sha256" in out, out)
    rc, out, _ = run_install(root, [fx_noinst, "--dry-run"])
    check("gl dry-run: installer missing -> STOP-IF (rc 2)", rc == 2 and "STOP-IF: GL installer missing" in out, out)
    rc, out, _ = run_install(root, [fx_badsha, "--dry-run", "--no-gl"])
    check("--no-gl skips the GL gate (kext only)", rc == 0 and "GL step SKIPPED" in out, out)
    # without python3 the (pre-existing) kext grep fallback cannot read the validated_builds
    # list, so STOP-IF 4 is bypassed with --force-build to reach the GL gate
    rc, out, _ = run_install(root, [fx_gl, "--dry-run", "--force-build"], no_python=True)
    check("gl block unreadable without python3 -> STOP-IF, not a silent skip",
          rc == 2 and "STOP-IF: manifest gl block lacks" in out, out)
    rc, out, _ = run_install(root, [fx_nogl, "--dry-run", "--force-build"], no_python=True)
    check("no-gl dry-run without python3 still passes (kext grep fallback)", rc == 0 and "DRY-RUN" in out, out)

    # ================================================================ install / rollback
    PFW = "Library/Apple/System/Library/PrivateFrameworks"
    GLREAL = PFW + "/UniqVGPUGL.bundle"
    GLLINK = "Library/GPUBundles/UniqVGPUGL.bundle"
    state_rel = "var/db/uniqvgpu-kext-backups/rollback-state.sh"

    print("[guest-install: gl bundle, fresh guest -> kext, AuxKC, then GL; --rollback removes GL]")
    root = make_root(tmp, "fresh")
    rc, out, calls = run_install(root, [fx_gl, "--no-reboot", "--yes"])
    seq = [l.split()[0] + " " + l.split()[1] for l in calls.splitlines()]
    check("install rc 0", rc == 0, out)
    check("GL installer called with install UniqVGPUGL <extracted> <sha>",
          any(l.startswith("glinst install UniqVGPUGL ") and l.endswith(" " + glsha)
              and "/gl/UniqVGPUGL.bundle " in l for l in calls.splitlines()), calls)
    check("GL step runs AFTER kmutil create + inspect",
          "glinst install" in seq and "kmutil create" in seq and "kmutil inspect" in seq
          and seq.index("glinst install") > seq.index("kmutil create")
          and seq.index("glinst install") > max(i for i, s in enumerate(seq) if s == "kmutil inspect"), seq)
    lk = os.path.join(root, GLLINK)
    # the layout itself is the install-gpu-bundle.sh double's (UD1-GLL: versioned dir UniqVGPUGL-<id>.bundle); the kext
    # path's contract here is the call, the GPU_BUNDLE_OK check and the recorded prior link/real forms
    glver = os.path.join(root, PFW, f"UniqVGPUGL-{glcd[:16]}.bundle")
    check("layout: link -> the installed version dir with the bundle's exe",
          os.path.islink(lk) and os.readlink(lk) == glver
          and sha_file(os.path.join(glver, "Contents/MacOS/UniqVGPUGL")) == glsha, out)
    st = open(os.path.join(root, state_rel)).read() if os.path.exists(os.path.join(root, state_rel)) else ""
    check("rollback state records GL prior = none + GL_MANAGED=1",
          "GL_PRIOR_REAL_KIND=none" in st and "GL_PRIOR_LINK_KIND=none" in st and st.rstrip().endswith("GL_MANAGED=1"), st)
    check("no reboot with --no-reboot; no retire without AppleVirglGL",
          "REBOOT" not in calls and "glinst retire" not in calls, calls)
    rc, out, _ = run_install(root, ["--rollback", "--no-reboot"])
    check("rollback removes the GL link + real dir and the kext",
          rc == 0 and not os.path.lexists(lk) and not os.path.lexists(os.path.join(root, GLREAL))
          and not os.path.exists(os.path.join(root, "Library/Extensions/UniqVGPU.kext")), out)

    print("[guest-install: a prior UniqVGPUGL existed -> backed up; --rollback restores it]")
    root = make_root(tmp, "prior")
    old_real = os.path.join(root, GLREAL)
    make_gl(os.path.dirname(old_real), b"OLD GL exe")
    os.makedirs(os.path.join(root, "Library/GPUBundles"))
    os.symlink(old_real, os.path.join(root, GLLINK))
    rc, out, _ = run_install(root, [fx_gl, "--no-reboot", "--yes"])
    check("install over a prior GL rc 0, new exe live through the link, prior dir kept intact",
          rc == 0 and sha_file(os.path.join(root, GLLINK, "Contents/MacOS/UniqVGPUGL")) == glsha
          and open(os.path.join(old_real, "Contents/MacOS/UniqVGPUGL"), "rb").read() == b"OLD GL exe", out)
    st = open(os.path.join(root, state_rel)).read() if rc == 0 else ""
    check("state: prior real dir backed up, prior link target recorded",
          "GL_PRIOR_REAL_KIND=dir" in st and f'GL_PRIOR_LINK_TARGET="{old_real}"' in st, st)
    rc, out, _ = run_install(root, ["--rollback", "--no-reboot"])
    check("rollback restores the prior GL bundle + link",
          rc == 0 and open(os.path.join(old_real, "Contents/MacOS/UniqVGPUGL"), "rb").read() == b"OLD GL exe"
          and os.readlink(os.path.join(root, GLLINK)) == old_real, out)

    print("[guest-install: leftover AppleVirglGL is retired; failing GL installer stops before reboot]")
    root = make_root(tmp, "retire")
    make_gl(os.path.join(root, "Library/GPUBundles"), b"x")
    os.rename(os.path.join(root, "Library/GPUBundles/UniqVGPUGL.bundle"),
              os.path.join(root, "Library/GPUBundles/AppleVirglGL.bundle"))
    rc, out, calls = run_install(root, [fx_gl, "--no-reboot", "--yes"])
    check("retire AppleVirglGL called + recorded",
          rc == 0 and "glinst retire AppleVirglGL" in calls
          and not os.path.lexists(os.path.join(root, "Library/GPUBundles/AppleVirglGL.bundle"))
          and 'GL_RETIRED="AppleVirglGL"' in open(os.path.join(root, state_rel)).read(), out)
    root = make_root(tmp, "glfail")
    rc, out, calls = run_install(root, [fx_gl, "--yes"], extra_env={"FAKE_GL_FAIL": "1"})
    check("GL installer failure -> STOP-IF rc 2, no reboot",
          rc == 2 and "STOP-IF: GL install did not report 'GPU_BUNDLE_OK UniqVGPUGL" in out and "REBOOT" not in calls, out)
    rc, out, _ = run_install(root, ["--rollback", "--no-reboot"])
    check("rollback after the GL failure restores the guest (kext + GL absent)",
          rc == 0 and not os.path.lexists(os.path.join(root, GLLINK))
          and not os.path.exists(os.path.join(root, "Library/Extensions/UniqVGPU.kext")), out)

    print("[guest-install: no-gl bundle and --no-gl install the kext only, exactly as before]")
    for tag, args in (("nogl", [fx_nogl]), ("optout", [fx_gl, "--no-gl"])):
        root = make_root(tmp, "k-" + tag)
        rc, out, calls = run_install(root, args + ["--no-reboot", "--yes"])
        st = open(os.path.join(root, state_rel)).read() if os.path.exists(os.path.join(root, state_rel)) else ""
        check(f"{tag}: kext installed, no GL call, no GL state",
              rc == 0 and os.path.exists(os.path.join(root, "Library/Extensions/UniqVGPU.kext"))
              and "glinst" not in calls and "GL_" not in st
              and not os.path.lexists(os.path.join(root, "Library/GPUBundles")), out)
        rc, out, _ = run_install(root, ["--rollback", "--no-reboot"])
        check(f"{tag}: rollback as before", rc == 0 and "GL:" not in out
              and not os.path.exists(os.path.join(root, "Library/Extensions/UniqVGPU.kext")), out)

    # ================================================================ static desktop picture
    wpd = os.path.join(src, "wp")
    write(os.path.join(wpd, "uniqvgpu-wallpaper.sh"), FAKE_WP_TOOL, 0o644)
    write(os.path.join(wpd, "uniqvgpu-wallpaper-set.js"), FAKE_WP_SETTER, 0o644)
    WPARGS = ["--wallpaper-tool", wpd]
    print("[mkbundle: --wallpaper-tool -> wallpaper block + wallpaper/ files in SHA256SUMS]")
    bw = os.path.join(tmp, "b-wp")
    rc, out = mkb(MKBUNDLE, bw, *base, "--kext", ktar, "--kext-sha", ksha, *GLARGS, *WPARGS, "--wallpaper-origin", "o")
    mw = json.load(open(os.path.join(bw, "uniq-vgpu-bundle.json"))) if rc == 0 else {}
    check("wp mkbundle rc 0", rc == 0, out)
    check("wp manifest block exact (default static picture)", mw.get("wallpaper") == {
        "tool": "wallpaper/uniqvgpu-wallpaper.sh", "setter": "wallpaper/uniqvgpu-wallpaper-set.js",
        "picture": PIC, "origin": "o"}, mw)
    sw = sums(bw) if rc == 0 else {}
    check("wp tool + setter in SHA256SUMS, verbatim, tool executable",
          rc == 0 and {"./wallpaper/uniqvgpu-wallpaper.sh", "./wallpaper/uniqvgpu-wallpaper-set.js"} <= set(sw)
          and set(sw) == files_of(bw)
          and open(os.path.join(bw, "wallpaper/uniqvgpu-wallpaper.sh")).read() == FAKE_WP_TOOL
          and os.stat(os.path.join(bw, "wallpaper/uniqvgpu-wallpaper.sh")).st_mode & 0o111, sw)
    rc, out = mkb(MKBUNDLE, os.path.join(tmp, "b-wppic"), *base, *WPARGS, "--wallpaper-picture", "/x/y.png")
    check("--wallpaper-picture recorded",
          rc == 0 and json.load(open(os.path.join(tmp, "b-wppic", "uniq-vgpu-bundle.json")))["wallpaper"]["picture"] == "/x/y.png", out)
    rc, out = mkb(MKBUNDLE, os.path.join(tmp, "b-wpnotool"), *base, "--wallpaper-picture", "/x/y.png")
    check("--wallpaper-picture without --wallpaper-tool refused", rc != 0, out)
    rc, out = mkb(MKBUNDLE, os.path.join(tmp, "b-wpbad"), *base, "--wallpaper-tool", src)
    check("--wallpaper-tool dir without the tool refused", rc != 0 and "has no uniqvgpu-wallpaper" in out, out)
    rc, out = mkb(MKBUNDLE, os.path.join(tmp, "b-wpguest"), "--name", "n", "--version", "1", *WPARGS)
    check("wallpaper-only guest bundle needs no envelope", rc == 0, out)
    check("gl bundle without --wallpaper-tool has no wallpaper block", "wallpaper" not in m1, m1)

    print("[guest-install: wallpaper step]")
    fx_wp = os.path.join(tmp, "fx-wp")
    r3, o3 = mkb(FIX_MKBUNDLE, fx_wp, "--name", "n", "--version", "1", "--envelope", "e", "--kext", ktar,
                 "--kext-sha", ksha, "--kext-uuid", KUUID, "--kext-build", "25C56", *GLARGS, *WPARGS)
    check("wp fixture built", r3 == 0, o3)
    root = make_root(tmp, "wpdry")
    rc, out, calls = run_install(root, [fx_wp, "--dry-run"])
    check("wp dry-run passes the wallpaper STOP-IF and makes no change",
          rc == 0 and "wallpaper tool + setter match SHA256SUMS" in out and f"would run: bash wallpaper/uniqvgpu-wallpaper.sh apply '{PIC}'" in out
          and "wp " not in calls, out + calls)
    fx_wpbad = os.path.join(tmp, "fx-wpbad")
    shutil.copytree(fx_wp, fx_wpbad, symlinks=True)
    with open(os.path.join(fx_wpbad, "wallpaper", "uniqvgpu-wallpaper.sh"), "a") as f:
        f.write("# tampered\n")
    rc, out, calls = run_install(root, [fx_wpbad, "--dry-run"])
    check("wp tool not matching SHA256SUMS -> STOP-IF (rc 2)",
          rc == 2 and "STOP-IF: wallpaper/uniqvgpu-wallpaper.sh sha256" in out, out)
    rc, out, calls = run_install(root, [fx_wpbad, "--no-reboot", "--yes"])
    check("wp tampered tool stops BEFORE any change (no kext, no GL, no wp call)",
          rc == 2 and "kmutil create" not in calls and "glinst" not in calls and "wp " not in calls
          and not os.path.exists(os.path.join(root, "Library/Extensions/UniqVGPU.kext")), out + calls)
    rc, out, _ = run_install(root, [fx_wp, "--dry-run", "--force-build"], no_python=True)
    check("wp block unreadable without python3 -> STOP-IF, not a silent skip",
          rc == 2 and ("STOP-IF: manifest gl block lacks" in out or "STOP-IF: manifest wallpaper block lacks" in out), out)

    root = make_root(tmp, "wp")
    rc, out, calls = run_install(root, [fx_wp, "--no-reboot", "--yes"])
    seq = [" ".join(l.split()[:2]) for l in calls.splitlines()]
    check("wp install rc 0 + OK line", rc == 0 and "OK  wallpaper: static picture set" in out, out)
    check("wp tool called with apply <picture> from the bundle",
          f"wp apply {PIC}" in calls.splitlines(), calls)
    check("wp step runs AFTER the GL install",
          "wp apply" in seq and "glinst install" in seq and seq.index("wp apply") > seq.index("glinst install"), seq)
    st = open(os.path.join(root, state_rel)).read() if os.path.exists(os.path.join(root, state_rel)) else ""
    check("rollback state records WALLPAPER_MANAGED=1", "WALLPAPER_MANAGED=1" in st, st)
    rc, out, calls = run_install(root, ["--rollback", "--no-reboot"])
    check("rollback runs the installed tool's revert, then the kext rollback",
          rc == 0 and "wp revert" in calls and "OK  wallpaper: prior desktop pictures restored" in out
          and not os.path.exists(os.path.join(root, "Library/Application Support/UniqVGPU/wallpaper"))
          and not os.path.exists(os.path.join(root, "Library/Extensions/UniqVGPU.kext")), out)

    root = make_root(tmp, "wpopt")
    rc, out, calls = run_install(root, [fx_wp, "--no-reboot", "--yes", "--no-wallpaper"])
    st = open(os.path.join(root, state_rel)).read() if os.path.exists(os.path.join(root, state_rel)) else ""
    check("--no-wallpaper: kext + GL installed, no wp call, no wallpaper state",
          rc == 0 and "wallpaper" in out and "SKIPPED" in out and "wp " not in calls and "WALLPAPER" not in st
          and os.path.lexists(os.path.join(root, GLLINK)), out + calls)
    rc, out, calls = run_install(root, ["--rollback", "--no-reboot"])
    check("--no-wallpaper: rollback makes no wp call", rc == 0 and "wp " not in calls, out + calls)

    root = make_root(tmp, "wpfail")
    rc, out, calls = run_install(root, [fx_wp, "--yes"], extra_env={"FAKE_WP_FAIL": "1"})
    st = open(os.path.join(root, state_rel)).read() if os.path.exists(os.path.join(root, state_rel)) else ""
    check("wp failure is a WARN: rc 0, kext + GL installed, reboot proceeds, state lets --rollback revert",
          rc == 0 and "WARN wallpaper step rc=1" in out and "REBOOT" in calls and "WALLPAPER_MANAGED=1" in st
          and os.path.lexists(os.path.join(root, GLLINK)), out + calls)

    root = make_root(tmp, "wpnone")
    rc, out, calls = run_install(root, [fx_gl, "--no-reboot", "--yes"])
    check("bundle without a wallpaper block: no wp call, no wallpaper output",
          rc == 0 and "wp " not in calls and "wallpaper" not in out, out + calls)

    # ================================================================ manifest reader (owner report 2026-11-28)
    print("[guest-install: manifest reader - plutil first, a python3 that runs second, grep last; empty fields stop by name]")
    root = make_root(tmp, "reader")
    add_reader_doubles(root, plutil=True)
    rc, out, calls = run_install(root, [fx_wp, "--dry-run"], stub_python=True)
    check("xcode-select python3 stub + plutil: reader plutil, every kext / gl / wallpaper field read, dry-run passes",
          rc == 0 and "manifest reader: plutil" in out and "DRY-RUN" in out and "build 25C56 in validated set" in out
          and "GL: STOP-IF checks passed" in out and "wallpaper: after the GL step it would run" in out, out)
    check("plutil reads the validated_builds array by count + index (kext.validated_builds, .0)",
          "plutil -type kext.validated_builds" in calls and "plutil -extract kext.validated_builds.0" in calls, calls)
    rc, out, _ = run_install(root, [fx_wp, "--dry-run"])
    check("working python3 + plutil: plutil is still the primary reader", rc == 0 and "manifest reader: plutil" in out, out)
    add_reader_doubles(root, plutil=False)
    rc, out, _ = run_install(root, [fx_wp, "--dry-run"])
    check("no plutil, working python3: reader python3 (the previous behaviour), dry-run passes",
          rc == 0 and "manifest reader: python3" in out and "DRY-RUN" in out, out)
    rc, out, _ = run_install(root, [fx_nogl, "--dry-run"], stub_python=True)
    check("xcode-select stub, no plutil: reader grep reads the kext block incl. validated_builds (no --force-build needed)",
          rc == 0 and "manifest reader: grep" in out and "build 25C56 in validated set" in out, out)
    rc, out, _ = run_install(root, [fx_gl, "--dry-run"], stub_python=True)
    check("xcode-select stub, no plutil, gl block: STOP-IF names the gl fields and the grep reader",
          rc == 2 and "STOP-IF: manifest gl block lacks gl.name gl.binary_sha256 gl.bundle gl.installer (reader grep" in out, out)
    rc, out, _ = run_install(root, [fx_wp, "--dry-run", "--no-gl"], stub_python=True)
    check("xcode-select stub, no plutil, wallpaper block: STOP-IF names the wallpaper fields and the reader",
          rc == 2 and "STOP-IF: manifest wallpaper block lacks wallpaper.tool wallpaper.setter wallpaper.picture (reader grep" in out, out)
    fx_nobundle = os.path.join(tmp, "fx-nobundle")
    shutil.copytree(fx_nogl, fx_nobundle)
    mfp = os.path.join(fx_nobundle, "uniq-vgpu-bundle.json")
    mf = json.load(open(mfp)); del mf["kext"]["bundle"]; mf["kext"]["uuid"] = ""
    json.dump(mf, open(mfp, "w"), indent=2)
    add_reader_doubles(root, plutil=True)
    rc, out, calls = run_install(root, [fx_nobundle, "--dry-run"], stub_python=True)
    check("a required field missing / empty: STOP-IF names it and the reader, before any kext path is used",
          rc == 2 and "STOP-IF: manifest field(s) kext.bundle kext.uuid read empty (reader plutil;" in out
          and "kext bundle is not a directory" not in out, out)

    # ================================================================ Mach-O LC_UUID reader (owner report 2026-11-29)
    print("[guest-install: LC_UUID read by perl (no developer tools); dwarfdump only when it really runs]")
    X2 = "0F1E2D3C-4B5A-6978-8796-A5B4C3D2E1F0"
    def uuid_fixture(tag, binary):
        d = os.path.join(tmp, "src-" + tag); os.makedirs(d)
        _, tp, sh = make_kext(d, binary)
        fx = os.path.join(tmp, "fx-" + tag)
        rc, o = mkb(FIX_MKBUNDLE, fx, "--name", "n", "--version", "1", "--envelope", "e", "--kext", tp,
                    "--kext-sha", sh, "--kext-uuid", KUUID, "--kext-build", "25C56")
        check("fixture " + tag + " built", rc == 0, o)
        return fx
    root = make_root(tmp, "uuid")
    rc, out, _ = run_install(root, [fx_nogl, "--dry-run"])
    check("thin x86_64 kext: reader perl, LC_UUID read and equal to the manifest uuid",
          rc == 0 and "Mach-O UUID reader: perl (x86_64 slice)" in out and "OK  binary uuid " + KUUID in out, out)
    write(os.path.join(root, "usr/bin/dwarfdump"), XCRUN_STUB, 0o755)
    rc, out, _ = run_install(root, [fx_nogl, "--dry-run"], stub_python=True)
    check("owner case: dwarfdump = xcrun stub, python3 = xcode-select stub -> perl reads the UUID, dry-run passes",
          rc == 0 and "Mach-O UUID reader: perl" in out and "OK  binary uuid " + KUUID in out and "DRY-RUN" in out, out)
    fx_fat = uuid_fixture("fat", macho_fat([(CPU_ARM64, 2, macho_thin(X2, CPU_ARM64, 2)), (CPU_X86_64, 3, macho_thin(KUUID))]))
    rc, out, _ = run_install(root, [fx_fat, "--dry-run"])
    check("fat arm64e + x86_64 kext: the x86_64 slice's LC_UUID is selected by cputype", rc == 0 and "OK  binary uuid " + KUUID in out, out)
    fx_fat64 = uuid_fixture("fat64", macho_fat([(CPU_X86_64, 3, macho_thin(KUUID)), (CPU_ARM64, 2, macho_thin(X2, CPU_ARM64, 2))], fat64=True))
    rc, out, _ = run_install(root, [fx_fat64, "--dry-run"])
    check("fat64 kext: the x86_64 slice's LC_UUID", rc == 0 and "OK  binary uuid " + KUUID in out, out)
    fx_32 = uuid_fixture("thin32", macho_thin(KUUID, bits=32))
    rc, out, _ = run_install(root, [fx_32, "--dry-run"])
    check("32-bit header (0xfeedface) parses too", rc == 0 and "OK  binary uuid " + KUUID in out, out)
    fx_arm = uuid_fixture("armonly", macho_thin(KUUID, CPU_ARM64, 2))
    rc, out, _ = run_install(root, [fx_arm, "--dry-run"])
    check("arm64-only kext on x86_64: STOP-IF names the reader and the reason, not an empty UUID",
          rc == 2 and "STOP-IF: LC_UUID of " in out and "unreadable (reader perl: slice cputype 0100000c, want 01000007)" in out, out)
    fx_junk = uuid_fixture("junk", b"\x7fELF not a mach-o binary at all")
    rc, out, _ = run_install(root, [fx_junk, "--dry-run"])
    check("non-Mach-O binary: STOP-IF names the reader and the parse error",
          rc == 2 and "unreadable (reader perl: not a little-endian Mach-O" in out, out)
    fx_trunc = uuid_fixture("trunc", macho_thin(KUUID)[:40])
    rc, out, _ = run_install(root, [fx_trunc, "--dry-run"])
    check("truncated Mach-O: STOP-IF (bounds-checked), no garbage UUID",
          rc == 2 and "unreadable (reader perl:" in out and "OK  binary uuid" not in out, out)
    os.remove(os.path.join(root, "usr/bin/perl"))
    rc, out, _ = run_install(root, [fx_nogl, "--dry-run"])
    check("no perl + dwarfdump stub: reader none -> STOP-IF naming it",
          rc == 2 and "Mach-O UUID reader: none" in out and "unreadable (reader none: no Mach-O reader" in out, out)
    write(os.path.join(root, "usr/bin/dwarfdump"), DOUBLES["usr/bin/dwarfdump"], 0o755)
    rc, out, _ = run_install(root, [fx_nogl, "--dry-run"])
    check("no perl, a dwarfdump that runs: reader dwarfdump (x86_64 line), dwarfdump only after its --version run",
          rc == 0 and "Mach-O UUID reader: dwarfdump" in out and "OK  binary uuid " + KUUID in out, out)

    live_gl_tests(tmp, src, kext, ktar, ksha, inst, glsha, glcd, oldcd, OLD_PAYLOAD, trustf, GLARGS, fx_nogl, swap_tar, avdcd)

    shutil.rmtree(tmp, ignore_errors=True)
    print()
    print(f"RESULT: {PASS} passed, {FAIL} failed")
    return 1 if FAIL else 0


def live_gl_tests(tmp, src, kext, ktar, ksha, inst, glsha, glcd, oldcd, old_payload, trustf, GLARGS, fx_nogl, swap_tar,
                  avdcd):
    """UD1-GLL QI-GL-01..03 (FIX_CANDIDATE UD1-GL-LAYOUT §4.3, §5): `--gl-only` changes only the GL bundle, live, through
    the bundle's install-gpu-bundle.sh (double: the fixed versioned interface); `--gl-rollback` activates the recorded
    previous. Oracle: §4.3/§4.4 + the fixed guest-script interface; the doubles are boundary doubles, not guest evidence."""
    PFW = "Library/Apple/System/Library/PrivateFrameworks"
    LINK = "Library/GPUBundles/UniqVGPUGL.bundle"
    KSTATE = "var/db/uniqvgpu-kext-backups/rollback-state.sh"
    LIVE = "var/db/uniqvgpu-kext-backups/gl-live"
    SENTINEL = "# kext rollback state written by an earlier kext install (SENTINEL)\nINSTALLED_DEST=\"/x\"\n"
    newid, oldid = glcd[:16], oldcd[:16]
    LOCK = "var/db/uniqvgpu-kext-backups/gl-live.lock"
    GUARD = "var/db/uniqvgpu-kext-backups/gl-live.guard"
    old_sha = sha(old_payload)

    def blob(rows):   # UniqVGPUTrustedGLBundles OSData as ioreg prints it: cdhash[20] + flags LE u32 per row
        return "".join(cd + struct.pack("<I", fl).hex() for cd, fl in rows)
    # the guest's LIVE trust (the kext's host-channel rows): N+1 and N with the gl family, an AVD-only row; it differs
    # from the manifest's package declaration on purpose (the installer must hand the live GL rows to install-gpu-bundle)
    live_rows = [(glcd, 1), (oldcd, 3), (avdcd, 2)]
    LIVE_ENV = {"FAKE_IOREG_TRUST": blob(live_rows), "FAKE_IOREG_TRUSTGEN": "2"}

    def vdir(root, vid):
        return os.path.join(root, PFW, "UniqVGPUGL.bundle" if vid == "legacy" else f"UniqVGPUGL-{vid}.bundle")

    def seed(root, legacy=False):
        """the guest before the live update: build N installed (versioned, by the double itself = the guest script), or
        today's legacy layout (real UniqVGPUGL.bundle + link); a kext rollback state that --gl-only must never touch"""
        if legacy:
            make_gl(os.path.join(root, PFW), old_payload)
            os.makedirs(os.path.join(root, "Library/GPUBundles"), exist_ok=True)
            os.symlink(vdir(root, "legacy"), os.path.join(root, LINK))
        else:
            g, s = make_gl(os.path.join(root, "seed-src"), old_payload)
            env = dict(os.environ, UNIQVGPU_GUEST_TEST_ROOT=root, FAKE_CALLS=os.path.join(root, "seed-calls.log"))
            p = subprocess.run(["/bin/bash", os.path.join(root, "pathbin/gl-installer-double"), "install", "UniqVGPUGL", g, s],
                               capture_output=True, text=True, env=env)
            check("seed: build N installed by the install-gpu-bundle.sh double", p.returncode == 0
                  and os.readlink(os.path.join(root, LINK)) == vdir(root, oldid), p.stdout + p.stderr)
        write(os.path.join(root, KSTATE), SENTINEL)

    def run1(root, args, extra_env=None, **kw):   # this run's calls only; the live trust unless overridden
        if os.path.exists(os.path.join(root, "calls.log")):
            os.remove(os.path.join(root, "calls.log"))
        return run_install(root, args, extra_env=dict(LIVE_ENV, **(extra_env or {})), **kw)

    def link_of(root):
        p = os.path.join(root, LINK)
        return os.readlink(p) if os.path.islink(p) else None

    def no_kext_steps(root, calls):
        return (not any(l.startswith(("kmutil", "ditto", "REBOOT")) for l in calls.splitlines())
                and not os.path.lexists(os.path.join(root, "Library/Extensions/UniqVGPU.kext"))
                and not os.path.exists(os.path.join(root, "Library/KernelCollections/AuxiliaryKernelExtensions.kc"))
                and open(os.path.join(root, KSTATE)).read() == SENTINEL)

    def unchanged(root, calls, before):
        return ("glinst" not in calls and link_of(root) == before and not os.path.exists(os.path.join(root, LIVE))
                and not os.path.lexists(os.path.join(root, LOCK)) and no_kext_steps(root, calls))

    def live_files(root):   # GL-live records and lock identities, byte for byte (None when absent)
        out = {}
        for rel in (LIVE + "/state.sh", LIVE + "/pending.sh", LOCK, GUARD):
            pth = os.path.join(root, rel)
            out[rel] = open(pth, "rb").read() if os.path.isfile(pth) else (os.path.lexists(pth) or None)
        return out

    print("[guest-install --gl-only fixtures (UD1-GLL; built with the fixture mkbundle)]")
    fx_live = os.path.join(tmp, "fx-live")
    fx_live_gl = os.path.join(tmp, "fx-live-glonly")
    r1, o1 = mkb(FIX_MKBUNDLE, fx_live, "--name", "n", "--version", "2", "--envelope", "e", "--kext", ktar,
                 "--kext-sha", ksha, "--kext-uuid", KUUID, "--kext-build", "25C56", *GLARGS, "--gl-trust", trustf)
    r2, o2 = mkb(FIX_MKBUNDLE, fx_live_gl, "--name", "n", "--version", "2", *GLARGS, "--gl-trust", trustf)
    check("live fixtures built (kext+gl bundle; guest-only gl bundle without a kext block)", r1 == 0 and r2 == 0, o1 + o2)
    if not (r1 == 0 and r2 == 0):
        return

    def lv(tag, resum=True, **kv):
        d = os.path.join(tmp, "fx-" + tag)
        shutil.copytree(fx_live, d, symlinks=True)
        edit_gl(d, resum=resum, **kv)
        return d
    other = "ab" * 20
    fx_nocd = lv("l-nocd", cdhash=None)
    fx_othercd = lv("l-othercd", cdhash=other, id=other[:16], trusted_cdhashes=[oldcd, glcd, other])
    fx_untrusted = lv("l-untrusted", trusted_cdhashes=[oldcd])
    fx_notrust = lv("l-notrust", trusted_cdhashes=None)
    fx_badid = lv("l-badid", id=oldid)
    fx_badtar = lv("l-badtar")
    swap_tar(fx_badtar)
    fx_mfedit = lv("l-mfedit", resum=False, trusted_cdhashes=[oldcd, glcd, "ab" * 20])   # manifest changed, sums not
    fx_nosums = lv("l-nosums")
    os.remove(os.path.join(fx_nosums, "SHA256SUMS"))
    fx_corrupt = lv("l-corrupt")   # not a tar, but its SHA256SUMS entry is updated: only extraction can refuse it
    ctar = os.path.join(fx_corrupt, "gl", "UniqVGPUGL.bundle.tar")
    bad = b"not a tar archive " * 64
    write(ctar, bad)
    sp = os.path.join(fx_corrupt, "SHA256SUMS")
    write(sp, "".join((sha(bad) + "  ./gl/UniqVGPUGL.bundle.tar\n") if l.endswith("  ./gl/UniqVGPUGL.bundle.tar\n")
                      else l for l in open(sp)))

    # ------------------------------------------------------------ QI-GL-01
    print("[QI-GL-01 guest-install --gl-only: live GL update, no kext/AuxKC/reboot step, previous id recorded]")
    root = make_root(tmp, "live")
    seed(root)
    rc, out, calls = run1(root, [fx_live, "--gl-only", "--dry-run"])
    check("--gl-only --dry-run: every GL STOP-IF passes, nothing changes (no installer call, link on N, no GL-live state)",
          rc == 0 and "DRY-RUN" in out and unchanged(root, calls, vdir(root, oldid))
          and not os.path.lexists(os.path.join(root, GUARD)), out + calls)
    rc, out, calls = run1(root, [fx_live, "--gl-only", "--yes"])
    lines = calls.splitlines()
    check("--gl-only rc 0", rc == 0, out)
    check("no kext/AuxKC/reboot step even with --yes: no kmutil, no ditto, no reboot; no kext, no AuxKC; kext rollback "
          "state untouched", rc == 0 and no_kext_steps(root, calls), calls)
    glc = [l.split() for l in lines if l.startswith("glinst ")]
    check("GL installer called once: install UniqVGPUGL <extracted bundle> <gl.binary_sha256> <gl.cdhash>",
          len(glc) == 1 and glc[0][1:3] == ["install", "UniqVGPUGL"] and glc[0][3].endswith("/gl/UniqVGPUGL.bundle")
          and glc[0][4:] == [glsha, glcd], glc)
    check("UNIQVGPU_GL_TRUST = the guest's LIVE GL-family rows (UniqVGPUTrustedGLBundles), not the manifest declaration",
          [l.split()[1:] for l in lines if l.startswith("glinst-trust")] == [[glcd, oldcd]], calls)
    check("IOGLBundleName read with ioreg -l -w0, CDHash with codesign -dvvv of the extracted bundle, before the install",
          "ioreg -l -w0" in lines and any(l.startswith("codesign -dvvv ") and l.endswith("/gl/UniqVGPUGL.bundle") for l in lines)
          and lines.index("ioreg -l -w0") < min([i for i, l in enumerate(lines) if l.startswith("glinst ")] or [-1]), calls)
    check("layout: the link flipped to UniqVGPUGL-<gl.id>.bundle; build N kept intact",
          link_of(root) == vdir(root, newid) and sha_file(os.path.join(vdir(root, newid), "Contents/MacOS/UniqVGPUGL")) == glsha
          and open(os.path.join(vdir(root, oldid), "Contents/MacOS/UniqVGPUGL"), "rb").read() == old_payload, out)
    st = read_state(os.path.join(root, LIVE, "state.sh"))
    check("GL-live state: active = gl.id + its sha, previous = N's id + N's sha (observed before the flip), UTC timestamp",
          st.get("GL_LIVE_ACTIVE") == newid and st.get("GL_LIVE_PREVIOUS") == oldid
          and st.get("GL_LIVE_ACTIVE_SHA") == glsha and st.get("GL_LIVE_PREVIOUS_SHA") == old_sha
          and re.fullmatch(r"\d{8}T\d{6}Z", st.get("GL_LIVE_TS", "")) is not None, st)
    saved = os.path.join(root, LIVE, st.get("GL_LIVE_INSTALLER", "-"))
    check("the qualified installer saved content-addressed (install-gpu-bundle.<sha>.sh = its bytes), recorded in the state",
          st.get("GL_LIVE_INSTALLER") == f"install-gpu-bundle.{B2_SHA256}.sh"
          and st.get("GL_LIVE_INSTALLER_SHA") == B2_SHA256
          and os.path.isfile(saved) and open(saved).read() == REVIEWED_B2, st)
    check("no pending record or legacy lock directory after a completed --gl-only; guard remains regular",
          not os.path.exists(os.path.join(root, LIVE, "pending.sh")) and not os.path.lexists(os.path.join(root, LOCK))
          and os.path.isfile(os.path.join(root, GUARD)) and not os.path.islink(os.path.join(root, GUARD)))
    check("output: GPU_BUNDLE_OK/ACTIVE/PREVIOUS shown; live now, new GL processes load it, running ones keep their "
          "image, no reboot",
          f"GPU_BUNDLE_OK UniqVGPUGL {glsha}" in out and f"GPU_BUNDLE_PREVIOUS UniqVGPUGL {oldid}" in out
          and f"GL LIVE: UniqVGPUGL {newid} is active" in out and "running GL processes keep" in out
          and "No reboot needed" in out, out)

    root = make_root(tmp, "live-plutil")
    seed(root)
    add_reader_doubles(root, plutil=True)
    rc, out, calls = run1(root, [fx_live_gl, "--gl-only", "--dry-run"], stub_python=True)
    check("guest-only GL bundle (no kext block), plutil reader (python3 = xcode-select stub): --gl-only dry-run passes",
          rc == 0 and "manifest reader: plutil" in out and "DRY-RUN" in out and "glinst" not in calls, out)

    root = make_root(tmp, "live-post")
    seed(root)
    rc, out, calls = run1(root, [fx_live, "--gl-only"], extra_env={"FAKE_GL_ACTIVE_ID": "0123456789abcdef"})
    st = read_state(os.path.join(root, LIVE, "state.sh"))
    check("installer reports an ACTIVE id other than gl.id while the link flipped: STOP-IF rc 2 naming the report; "
          "the state records the link's truth (active N+1, previous N), no pending record",
          rc == 2 and "STOP-IF:" in out and "ACTIVE '0123456789abcdef'" in out and link_of(root) == vdir(root, newid)
          and st.get("GL_LIVE_ACTIVE") == newid and st.get("GL_LIVE_PREVIOUS") == oldid
          and not os.path.exists(os.path.join(root, LIVE, "pending.sh")), out)
    root = make_root(tmp, "live-fail")
    seed(root)
    rc, out, calls = run1(root, [fx_live, "--gl-only"], extra_env={"FAKE_GL_FAIL": "1"})
    check("installer fails before the flip -> STOP-IF rc 2 naming GPU_BUNDLE_OK, link on N, no GL-live state or "
          "pending record, lock released, no kext step",
          rc == 2 and f"GPU_BUNDLE_OK UniqVGPUGL {glsha}" in out and no_kext_steps(root, calls)
          and link_of(root) == vdir(root, oldid) and not os.path.exists(os.path.join(root, LIVE, "state.sh"))
          and not os.path.exists(os.path.join(root, LIVE, "pending.sh")) and not os.path.lexists(os.path.join(root, LOCK)),
          out)

    # ------------------------------------------------------------ QI-GL-02
    print("[QI-GL-02 guest-install --gl-only: STOP-IF before any change]")
    root = make_root(tmp, "live-stop")
    seed(root)
    before = vdir(root, oldid)
    for name, fx, env, needle in (
            ("IOGLBundleName not published this boot (reboot-class)", fx_live, {"FAKE_IOREG_GL": ""},
             'IOGLBundleName = "UniqVGPUGL" is not published this boot'),
            ("IOGLBundleName names another bundle", fx_live, {"FAKE_IOREG_GL": "UniqVGPUGLX"},
             'IOGLBundleName = "UniqVGPUGL" is not published this boot'),
            ("extracted bundle CDHash != manifest gl.cdhash", fx_othercd, {},
             f"CDHash {glcd} != manifest gl.cdhash {other}"),
            ("CDHash not in gl.trusted_cdhashes", fx_untrusted, {}, f"{glcd} is not in the manifest gl.trusted_cdhashes"),
            ("manifest without gl.trusted_cdhashes", fx_notrust, {}, f"{glcd} is not in the manifest gl.trusted_cdhashes"),
            ("manifest without gl.cdhash", fx_nocd, {}, "lacks gl.cdhash"),
            ("gl.id != the first 16 hex of gl.cdhash", fx_badid, {}, "gl.id"),
            ("codesign reads no CDHash (unsigned build)", fx_live, {"FAKE_CODESIGN_UNSIGNED": "1"}, "codesign -dvvv"),
            ("gl tar not matching SHA256SUMS", fx_badtar, {}, "gl/UniqVGPUGL.bundle.tar sha256"),
            ("bundle without a gl block", fx_nogl, {}, "no gl block"),
            # r2 item 2: the live trust at the activation boundary, never the manifest declaration
            ("live trust lacks the build (host has not served N+1)", fx_live,
             {"FAKE_IOREG_TRUST": blob([(oldcd, 1)])}, f"{glcd} is not in the guest's live GL trust"),
            ("live row for the build carries only the AVD family", fx_live,
             {"FAKE_IOREG_TRUST": blob([(glcd, 2), (oldcd, 1)])}, f"{glcd} is not in the guest's live GL trust"),
            ("the kext publishes no UniqVGPUTrustedGLBundles", fx_live, {"FAKE_IOREG_TRUST": None},
             "shows 0 UniqVGPUTrustedGLBundles"),
            ("UniqVGPUTrustGeneration missing", fx_live, {"FAKE_IOREG_TRUSTGEN": ""}, "UniqVGPUTrustGeneration"),
            ("UniqVGPUTrustGeneration 0", fx_live, {"FAKE_IOREG_TRUSTGEN": "0"}, "UniqVGPUTrustGeneration"),
            ("trust rows not a multiple of 24 bytes", fx_live, {"FAKE_IOREG_TRUST": blob(live_rows)[:-2]},
             "rows of 24 bytes"),
            ("trust row with a reserved flag bit", fx_live, {"FAKE_IOREG_TRUST": blob([(glcd, 5)])}, "flags 05000000"),
            # r2 item 4: a qualified codesign inspection
            ("codesign exits 1 after printing a CDHash", fx_live, {"FAKE_CODESIGN_RC": "1"}, "codesign -dvvv exited 1"),
            # r2 item 3: live integrity can neither be skipped nor detached
            ("bundle without SHA256SUMS", fx_nosums, {}, "requires the bundle's SHA256SUMS"),
            ("manifest changed after packaging (not in SHA256SUMS)", fx_mfedit, {}, "uniq-vgpu-bundle.json sha256"),
            ("GL tar that matches SHA256SUMS but cannot be extracted", fx_corrupt, {}, "GL tar extract failed")):
        rc, out, calls = run1(root, [fx, "--gl-only"], extra_env=env)
        check(f"{name}: STOP-IF rc 2, nothing changed", rc == 2 and "STOP-IF:" in out and needle in out
              and unchanged(root, calls, before), out + calls)
    for name, args, needle in (
            ("--gl-only with --no-gl", [fx_live, "--gl-only", "--no-gl"], "exclude"),
            ("--gl-only with --rollback", [fx_live, "--gl-only", "--rollback"], "exclude"),
            ("--gl-only with --gl-rollback", [fx_live, "--gl-only", "--gl-rollback"], "exclude"),
            ("--gl-only on a .kext dir", [kext, "--gl-only"], "bundle directory"),
            ("--gl-only on a .tar", [ktar, "--gl-only"], "bundle directory"),
            ("--gl-only without a source", ["--gl-only"], "bundle directory")):
        rc, out, calls = run1(root, args)
        check(f"{name}: STOP-IF rc 2, nothing changed (kext state too)", rc == 2 and "STOP-IF:" in out and needle in out
              and unchanged(root, calls, before), out + calls)

    # ------------------------------------------------------------ QI-GL-03
    print("[QI-GL-03 guest-install --gl-rollback: activate the recorded previous, swap the state]")
    root = make_root(tmp, "live-rb")
    seed(root)
    fxc = os.path.join(tmp, "fx-live-rb")
    shutil.copytree(fx_live, fxc, symlinks=True)
    rc, out, _ = run1(root, [fxc, "--gl-only"])
    check("setup: --gl-only installed N+1", rc == 0 and link_of(root) == vdir(root, newid), out)
    shutil.rmtree(fxc)                                    # the rollback must need only the saved installer
    rc, out, calls = run1(root, ["--gl-rollback", "--yes"])
    check("--gl-rollback rc 0; the saved installer runs exactly `activate UniqVGPUGL <previous id>`",
          rc == 0 and [l for l in calls.splitlines() if l.startswith("glinst ")] == [f"glinst activate UniqVGPUGL {oldid}"],
          out + calls)
    check("activate runs with UNIQVGPU_GL_TRUST = the live GL rows (r2 item 2)",
          [l.split()[1:] for l in calls.splitlines() if l.startswith("glinst-trust")] == [[glcd, oldcd]], calls)
    check("link back on N, N+1 kept; no kext/AuxKC/reboot step", link_of(root) == vdir(root, oldid)
          and os.path.isdir(vdir(root, newid)) and no_kext_steps(root, calls), out + calls)
    st = read_state(os.path.join(root, LIVE, "state.sh"))
    check("state swapped: GL_LIVE_ACTIVE = N, GL_LIVE_PREVIOUS = N+1",
          st.get("GL_LIVE_ACTIVE") == oldid and st.get("GL_LIVE_PREVIOUS") == newid, st)
    check("output: rolled back live, no reboot", f"GL ROLLED BACK: UniqVGPUGL {oldid} is active" in out
          and "No reboot needed" in out, out)
    rc, out, calls = run1(root, ["--gl-rollback"])
    st = read_state(os.path.join(root, LIVE, "state.sh"))
    check("a second --gl-rollback flips forward to N+1 (one-flip both ways)",
          rc == 0 and link_of(root) == vdir(root, newid) and st.get("GL_LIVE_ACTIVE") == newid
          and st.get("GL_LIVE_PREVIOUS") == oldid, out + calls)

    root = make_root(tmp, "live-legacy")
    seed(root, legacy=True)
    rc, out, _ = run1(root, [fx_live, "--gl-only"])
    st = read_state(os.path.join(root, LIVE, "state.sh"))
    check("migration: --gl-only over today's legacy layout records GL_LIVE_PREVIOUS=legacy",
          rc == 0 and link_of(root) == vdir(root, newid) and st.get("GL_LIVE_PREVIOUS") == "legacy", out)
    rc, out, calls = run1(root, ["--gl-rollback"])
    check("--gl-rollback to legacy: activate UniqVGPUGL legacy, link back on the legacy dir",
          rc == 0 and "glinst activate UniqVGPUGL legacy" in calls.splitlines()
          and link_of(root) == vdir(root, "legacy"), out + calls)

    root = make_root(tmp, "live-rb-stop")
    seed(root)
    rc, out, calls = run1(root, ["--gl-rollback"])
    check("--gl-rollback without GL-live state: STOP-IF rc 2, nothing changed",
          rc == 2 and "STOP-IF: no GL-live state" in out and unchanged(root, calls, vdir(root, oldid)), out + calls)
    write(os.path.join(root, LIVE, "install-gpu-bundle.sh"), FAKE_GL_INSTALLER, 0o755)
    write(os.path.join(root, LIVE, "state.sh"),
          f'GL_LIVE_ACTIVE="{oldid}"\nGL_LIVE_PREVIOUS="none"\nGL_LIVE_TS="20261203T000000Z"\n')
    rc, out, calls = run1(root, ["--gl-rollback"])
    check("--gl-rollback when the previous is none: STOP-IF rc 2, no installer call",
          rc == 2 and "STOP-IF:" in out and "no previous" in out and "glinst" not in calls
          and link_of(root) == vdir(root, oldid), out + calls)
    for name, args, needle in (("--gl-rollback with --rollback", ["--gl-rollback", "--rollback"], "exclude"),
                               ("--gl-rollback with a bundle dir", [fx_live, "--gl-rollback"], "takes no")):
        rc, out, calls = run1(root, args)
        check(f"{name}: STOP-IF rc 2, nothing changed (kext state too)", rc == 2 and "STOP-IF:" in out and needle in out
              and "glinst" not in calls and link_of(root) == vdir(root, oldid) and no_kext_steps(root, calls), out + calls)

    live_r2_tests(tmp, fx_live, glsha, glcd, oldcd, oldid, newid, old_sha, avdcd, seed, run1, link_of, vdir, unchanged,
                  no_kext_steps, live_files, blob, LIVE_ENV, LIVE, LOCK, KSTATE, SENTINEL)


def mkbundle_identity_r2(tmp, src, base, GLARGS, gl, glsha, glcd, inst):
    """r2 item 4 (+ the item-1 grammar is above): the shipped identity is chosen from the final, unambiguous bytes; a
    failed or ambiguous inspection publishes nothing. Control: the reviewed thin GL tar with the real ipsw."""
    print("[mkbundle r2: qualified identity of the final shipped bytes (item 4)]")
    exe = "UniqVGPUGL.bundle/Contents/MacOS/UniqVGPUGL"
    junk = os.path.join(src, "junk-exe")
    write(junk, macho_gl(b" other bytes an extractor would stage"), 0o755)

    def dup_tar(tag, name):
        p = os.path.join(src, f"dup-{tag}.tar")
        with tarfile.open(p, "w") as t:
            t.add(gl, arcname="UniqVGPUGL.bundle")
            ti = t.gettarinfo(junk, arcname=name)
            with open(junk, "rb") as f:
                t.addfile(ti, f)
        return p
    for tag, name in (("dotslash", "./" + exe), ("slashes", exe.replace("/MacOS/", "//MacOS/"))):
        d = os.path.join(tmp, "b-dup-" + tag)
        rc, out = mkb(MKBUNDLE, d, *base, "--gl-bundle", dup_tar(tag, name), "--gl-sha", glsha, "--gl-installer", inst)
        check(f"GL tar with a second executable member ({name!r}): refused as ambiguous, no manifest",
              rc != 0 and not manifest(d), out)
    for tag, rel in (("tar", "gl/UniqVGPUGL.bundle.tar"), ("manifest", "uniq-vgpu-bundle.json"), ("sums", "SHA256SUMS"),
                     ("escape", "../outside"), ("dotdir", "./gl/../gl/x")):
        d = os.path.join(tmp, "b-extra-" + tag)
        rc, out = mkb(MKBUNDLE, d, *base, *GLARGS, "--extra", f"{rel}={junk}")
        check(f"--extra {rel}: refused (an owned package path or outside OUTDIR), nothing written",
              rc != 0 and not manifest(d) and not os.path.exists(os.path.join(d, "gl")), out)
    for tag, env, what in (("rc1", {"FAKE_IPSW_RC": "1"}, "ipsw exits 1 after printing a CDHash"),
                           ("two", {"FAKE_IPSW_TWO": "1"}, "ipsw prints two CDHash lines")):
        d = os.path.join(tmp, "b-ipsw-" + tag)
        rc, out = mkb(MKBUNDLE, d, *base, *GLARGS, env=dict(MKB_ENV, **env))
        check(f"{what}: refused, no manifest", rc != 0 and not manifest(d), out)
    g2, s2 = make_gl(os.path.join(src, "notmacho"), b"not a Mach-O executable")
    for tag, extra, env in (("ipsw", [], None), ("given", ["--gl-cdhash", glcd], {"IPSW": None, "PATH": os.path.join(src, "empty-path")})):
        d = os.path.join(tmp, "b-notmacho-" + tag)
        rc, out = mkb(MKBUNDLE, d, *base, "--gl-bundle", g2, "--gl-sha", s2, "--gl-installer", inst, *extra, env=env)
        check(f"a GL executable that is not a thin supported Mach-O ({tag}): refused, no manifest",
              rc != 0 and not manifest(d), out)
    # control: the reviewed thin executable, real ipsw
    ok_ctl = os.path.isfile(REAL_GL_TAR) and os.path.isfile(REAL_IPSW)
    check("control inputs present (reviewed GL tar, real ipsw)", ok_ctl, (REAL_GL_TAR, REAL_IPSW))
    if ok_ctl:
        with tarfile.open(REAL_GL_TAR) as t:
            rsha = sha(t.extractfile(exe).read())
        d = os.path.join(tmp, "b-real")
        rc, out = mkb(MKBUNDLE, d, *base, "--gl-bundle", REAL_GL_TAR, "--gl-sha", rsha, "--gl-installer", inst,
                      env=dict(MKB_ENV, IPSW=REAL_IPSW))
        g = manifest(d).get("gl", {})
        check("control: the reviewed thin GL tar with the real ipsw -> gl.cdhash = the gpugate floor pin, gl.id = its "
              "first 16", rc == 0 and g.get("cdhash") == PIN and g.get("id") == PIN[:16] and g.get("binary_sha256") == rsha,
              out)


def start_install(root, args, extra_env):
    env = dict(os.environ)
    env.update({"UNIQVGPU_GUEST_TEST_ROOT": root, "FAKE_CALLS": os.path.join(root, "calls.log"),
                "PATH": os.path.join(root, "pathbin") + os.pathsep + os.environ["PATH"]})
    env.update(extra_env)
    return subprocess.Popen(["/bin/bash", INSTALL] + args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                            env=env)


def live_r2_tests(tmp, fx_live, glsha, glcd, oldcd, oldid, newid, old_sha, avdcd, seed, run1, link_of, vdir, unchanged,
                  no_kext_steps, live_files, blob, LIVE_ENV, LIVE, LOCK, KSTATE, SENTINEL):
    """r2 items 2, 3, 5, 6 on the live paths (boundary doubles; not guest evidence)."""
    GUARD = os.path.join(os.path.dirname(LOCK), "gl-live.guard")
    def glinst(calls):
        return [l for l in calls.splitlines() if l.startswith("glinst ")]

    def fresh(tag):
        r = make_root(tmp, tag)
        seed(r)
        return r

    def to_new(root, tag):
        fx = os.path.join(tmp, "fx-" + tag)
        shutil.copytree(fx_live, fx, symlinks=True)
        rc, out, _ = run1(root, [fx, "--gl-only"])
        check(f"setup {tag}: --gl-only installed N+1", rc == 0 and link_of(root) == vdir(root, newid), out)
        return fx

    st_path = lambda root: os.path.join(root, LIVE, "state.sh")

    print("[r2 item 3: the live install runs and saves only the qualified (staged) bytes]")
    root = fresh("r2-tamper")
    fx = os.path.join(tmp, "fx-r2-tamper")
    shutil.copytree(fx_live, fx, symlinks=True)
    tampered = os.path.join(tmp, "tampered-installer.sh")
    write(tampered, '#!/bin/bash\necho "glinst TAMPERED $*" >> "$FAKE_CALLS"\nexit 0\n', 0o755)
    other = os.path.join(tmp, "tampered-gl")
    g2, _ = make_gl(other, macho_gl(b" TAMPERED build"))
    hook = (f"cp {tampered} {fx}/gl/install-gpu-bundle.sh; "
            f"tar cf {fx}/gl/UniqVGPUGL.bundle.tar -C {other} UniqVGPUGL.bundle")
    rc, out, calls = run1(root, [fx, "--gl-only"], extra_env={"FAKE_IOREG_HOOK": hook})
    st = read_state(st_path(root))
    saved = os.path.join(root, LIVE, st.get("GL_LIVE_INSTALLER", "-"))
    check("source installer + tar replaced after qualification: the staged installer runs (no TAMPERED call), the "
          "staged build is installed, the saved installer is the qualified bytes",
          rc == 0 and "TAMPERED" not in calls and open(fx + "/gl/install-gpu-bundle.sh").read().count("TAMPERED") == 1
          and link_of(root) == vdir(root, newid)
          and sha_file(os.path.join(vdir(root, newid), "Contents/MacOS/UniqVGPUGL")) == glsha
          and os.path.isfile(saved) and open(saved).read() == REVIEWED_B2, out + calls)
    root = fresh("r2-mktemp")
    os.remove(os.path.join(root, "usr/bin/mktemp"))
    write(os.path.join(root, "usr/bin/mktemp"), "#!/bin/sh\necho 'mktemp: No space left on device' >&2\nexit 1\n", 0o755)
    rc, out, calls = run1(root, [fx_live, "--gl-only"])
    check("the private work directory cannot be created: STOP-IF rc 2 before any use of WORK, nothing changed",
          rc == 2 and "could not create a private work directory" in out and unchanged(root, calls, vdir(root, oldid)),
          out + calls)

    print("[r2 item 5: one qualified transition - same id, post-flip error, interrupted save, overlap]")
    root = fresh("r2-same")
    to_new(root, "r2-same")
    before = live_files(root)
    rc, out, calls = run1(root, [fx_live, "--gl-only"])
    check("--gl-only of the active build: rc 0 'already active', no installer call, link + state + lock unchanged",
          rc == 0 and "already active" in out and not glinst(calls) and link_of(root) == vdir(root, newid)
          and live_files(root) == before, out + calls)

    root = fresh("r2-postflip")
    rc, out, calls = run1(root, [fx_live, "--gl-only"], extra_env={"FAKE_GL_FAIL_AFTER_FLIP": "1"})
    st = read_state(st_path(root))
    check("installer fails AFTER the flip: STOP-IF rc 2; the state records the link's truth (active N+1 + sha, previous "
          "N + sha), no pending record, lock released",
          rc == 2 and "STOP-IF:" in out and link_of(root) == vdir(root, newid) and st.get("GL_LIVE_ACTIVE") == newid
          and st.get("GL_LIVE_ACTIVE_SHA") == glsha and st.get("GL_LIVE_PREVIOUS") == oldid
          and st.get("GL_LIVE_PREVIOUS_SHA") == old_sha and not os.path.exists(os.path.join(root, LIVE, "pending.sh"))
          and not os.path.lexists(os.path.join(root, LOCK)), out)
    rc, out, calls = run1(root, ["--gl-rollback"])
    check("... and --gl-rollback from that state returns to N", rc == 0 and link_of(root) == vdir(root, oldid), out)

    root = fresh("r2-kill")
    rc, out, calls = run1(root, [fx_live, "--gl-only"], extra_env={"FAKE_GL_DIE_AFTER_FLIP": "1"})
    pend = read_state(os.path.join(root, LIVE, "pending.sh"))
    check("the wrapper killed right after the flip: link on N+1, the pending record names N -> N+1 with both shas",
          rc != 0 and link_of(root) == vdir(root, newid) and pend.get("GL_PEND_FROM") == oldid
          and pend.get("GL_PEND_TO") == newid and pend.get("GL_PEND_FROM_SHA") == old_sha
          and pend.get("GL_PEND_TO_SHA") == glsha, f"rc={rc} pend={pend} {out}")
    rc, out, calls = run1(root, ["--gl-rollback"])
    st = read_state(st_path(root))
    check("the next live run acquires the guard, commits the pending transition from the link, then rolls back "
          "to N: link on N, state active N / previous N+1, no pending record",
          rc == 0 and os.path.isfile(os.path.join(root, GUARD)) and "pending transition committed" in out
          and link_of(root) == vdir(root, oldid)
          and st.get("GL_LIVE_ACTIVE") == oldid and st.get("GL_LIVE_PREVIOUS") == newid
          and not os.path.exists(os.path.join(root, LIVE, "pending.sh")), out + calls)

    root = fresh("r2-overlap")
    hold = os.path.join(tmp, "r2-hold")
    env1 = dict(LIVE_ENV, FAKE_GL_HOLD=hold)
    p1 = start_install(root, [fx_live, "--gl-only"], env1)
    t0 = time.time()
    while not os.path.exists(hold + ".entered") and time.time() - t0 < 20 and p1.poll() is None:
        time.sleep(0.05)
    entered = os.path.exists(hold + ".entered")
    rc2, out2, _ = run_install(root, [fx_live, "--gl-only"], extra_env=LIVE_ENV)
    rc3, out3, _ = run_install(root, ["--gl-rollback"], extra_env=LIVE_ENV)
    link_mid = link_of(root)
    write(hold + ".release", "")
    out1, _ = p1.communicate(timeout=60)
    st = read_state(st_path(root))
    check("overlapping live operations: while the first holds the GL-live lock in its installer, a second --gl-only and "
          "a --gl-rollback stop (rc 2, nothing changed); the first completes and its state matches the link",
          entered and rc2 == 2 and "another GL live operation holds" in out2 and rc3 == 2
          and "another GL live operation holds" in out3 and link_mid == vdir(root, oldid) and p1.returncode == 0
          and link_of(root) == vdir(root, newid) and st.get("GL_LIVE_ACTIVE") == newid and st.get("GL_LIVE_PREVIOUS") == oldid,
          f"entered={entered} rc2={rc2} rc3={rc3} p1={p1.returncode}\n{out2}\n{out3}\n{out1}")

    print("[r2 items 2, 5, 6: --gl-rollback checks the exact previous target and live trust before any change]")
    root = fresh("r2-rb")
    to_new(root, "r2-rb")
    base_files = live_files(root)

    def rb_refused(name, args, env, needle, prep=None, undo=None):
        if prep:
            prep()
        rc, out, calls = run1(root, args, extra_env=env)
        if undo:
            undo()
        check(f"{name}: STOP-IF rc 2, link + GL-live state + lock unchanged, no installer call, kext state intact",
              rc == 2 and "STOP-IF:" in out and needle in out and not glinst(calls) and link_of(root) == vdir(root, newid)
              and live_files(root) == base_files and no_kext_steps(root, calls), out + calls)
    rb_refused("previous build's row removed from the live trust", ["--gl-rollback"],
               {"FAKE_IOREG_TRUST": blob([(glcd, 1), (oldcd, 2)])}, f"{oldcd} is not in the guest's live GL trust")
    rb_refused("IOGLBundleName not published this boot", ["--gl-rollback"], {"FAKE_IOREG_GL": ""},
               'IOGLBundleName = "UniqVGPUGL" is not published this boot')
    pexe = os.path.join(vdir(root, oldid), "Contents/MacOS/UniqVGPUGL")
    keep = open(pexe, "rb").read()
    rb_refused("previous version directory holds other bytes than recorded", ["--gl-rollback"], {},
               "not the recorded", prep=lambda: write(pexe, keep + b"x"), undo=lambda: write(pexe, keep))
    lk = os.path.join(root, "Library/GPUBundles/UniqVGPUGL.bundle")

    def repoint(t):
        os.remove(lk)
        os.symlink(t, lk)
    rb_refused("link changed outside --gl-only/--gl-rollback (state records another active)", ["--gl-rollback"], {},
               "changed outside", prep=lambda: repoint(vdir(root, oldid)), undo=lambda: repoint(vdir(root, newid)))
    sv = os.path.join(root, LIVE, read_state(st_path(root)).get("GL_LIVE_INSTALLER", "-"))
    sv_keep = open(sv).read() if os.path.isfile(sv) else ""
    rb_refused("saved installer bytes changed", ["--gl-rollback"], {}, "does not have the recorded sha",
               prep=lambda: write(sv, sv_keep + "# changed\n"), undo=lambda: write(sv, sv_keep))
    rb_refused("--rollback (kext) with --dry-run", ["--rollback", "--dry-run"], {}, "no dry-run")
    for flag in ("--dry-run", "--check"):
        rc, out, calls = run1(root, ["--gl-rollback", flag])
        check(f"--gl-rollback {flag}: rc 0, every check reported, no installer call, link + state + lock unchanged",
              rc == 0 and "DRY-RUN (--gl-rollback)" in out and not glinst(calls) and link_of(root) == vdir(root, newid)
              and live_files(root) == base_files and no_kext_steps(root, calls), out + calls)
    rc, out, calls = run1(root, ["--gl-rollback"], extra_env={"FAKE_GL_REPORT_PREVIOUS": "deadbeefdeadbeef"})
    st = read_state(st_path(root))
    check("activate reports a predecessor other than the recorded active: STOP-IF rc 2 naming it; the state records the "
          "observed transition (active N, previous N+1), never the reported id",
          rc == 2 and "PREVIOUS 'deadbeefdeadbeef'" in out and link_of(root) == vdir(root, oldid)
          and st.get("GL_LIVE_ACTIVE") == oldid and st.get("GL_LIVE_PREVIOUS") == newid, out)



if __name__ == "__main__":
    sys.exit(main())
