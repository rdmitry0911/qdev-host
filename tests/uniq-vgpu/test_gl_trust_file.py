#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Off-host tests: bin/uniq-vgpu-gl-trust, the host GL trust file the QMetal Session serves as UQTL (UD1-W1 CH-f,
apple-virgl analysis/20261203-FIX-CANDIDATE-UD1-HOST-CHANNEL.md section 4 CH-1 "Host"; r2: QMAC ruling
20261203T114638Z items 1-5).

  UNIQVGPU_GL_TAR=<reviewed UniqVGPUGL.bundle.tar> UNIQVGPU_QMETAL_SRC=<QMetal tree> \
      python3 tests/uniq-vgpu/test_gl_trust_file.py

  TF-01 the cdhash of a real reviewed GL bundle (tar and directory forms) is gen-allow.sh's value: oracle = the
        apple-virgl gpugate_allow.h pin 8f1864f5bba88c957318c72577d36013c8aadfb2 of
        evidence/runs/hzbp-fwdcap-20261127/bundle/UniqVGPUGL.bundle.tar (ipsw CDHash, first 40 hex);
  TF-02 written format: header comment, rows '<40 hex> <families>' sorted, one row per cdhash (families merged);
  TF-03 --keep carries an earlier file's rows (N -> {N, N+1}); rewriting without it drops them ({N+1});
  TF-04 refusals (non-zero exit, OUT untouched): more than 8 rows, a malformed hash, an unknown family, a tar without the
        executable, nothing to write; --check accepts a valid file and refuses an invalid one;
  TF-05 (item 1) one grammar: for every fixture (consumer spellings, the exact 64 KiB limit, separators the Session does
        not treat as separators, non-regular files) the verdict and rows of --check equal the QMetal Session's own
        load_trust_file (tests/uniq-vgpu/trust_grammar_oracle.cpp compiled against UNIQVGPU_QMETAL_SRC), and the oracle's
        verdict equals the expectation read from qmu_host_channel.h; --keep accepts exactly what the Session accepts and
        writes the same rows canonically;
  TF-06 (item 2) a qualified inspection: ipsw exit != 0 with a printed digest, two CDHash lines, no CDHash, a fat or
        non-Mach-O executable publish nothing;
  TF-07 (item 3) one supported executable entry: duplicate normalized members, link members, members outside the bundle
        or escaping, a symlinked executable in a directory are refused; the reviewed thin tar and directory are TF-01;
  TF-08 (item 4) publication: a planted OUT.tmp is never written through; two concurrent --keep writers of one OUT keep
        both rows; an old reader keeps the complete predecessor, a new one sees the complete successor; a failed update
        and an unwritable directory leave the predecessor byte-identical with no publish-file residue;
  TF-09 (item 5) the help names the transport the Session reads (QMU_GL_TRUST), not a device argument gl_trust=.
ipsw (IPSW env, PATH or /home/dima/bin/ipsw) is a real dependency, as in gen-allow.sh. The TF-06 ipsw doubles and the
TF-08 delay wrapper (sleep, then the real ipsw) are scoped to this file and model only ipsw's exit/output contract.
"""
import os, shutil, stat, subprocess, sys, tarfile, tempfile, time

HERE = os.path.dirname(os.path.abspath(__file__))
BIN_DIR = os.environ.get("UNIQVGPU_BIN_DIR") or os.path.abspath(os.path.join(HERE, "..", "..", "bin"))
TOOL = os.path.join(BIN_DIR, "uniq-vgpu-gl-trust")
GL_TAR = os.environ.get("UNIQVGPU_GL_TAR") or \
    "/srv/project/apple-virgl-wt-cursor-frame0/evidence/runs/hzbp-fwdcap-20261127/bundle/UniqVGPUGL.bundle.tar"
QMETAL = os.environ.get("UNIQVGPU_QMETAL_SRC", "")
REAL_IPSW = os.environ.get("IPSW") or shutil.which("ipsw") or "/home/dima/bin/ipsw"
PIN = "8f1864f5bba88c957318c72577d36013c8aadfb2"
PASS = FAIL = 0


def check(name, cond, detail=""):
    global PASS, FAIL
    if cond:
        PASS += 1
        print(f"  PASS {name}")
    else:
        FAIL += 1
        print(f"  FAIL {name}  {str(detail)[-800:]}")


def run(*args, env=None, timeout=60):
    e = dict(os.environ)
    e.update(env or {})
    try:
        p = subprocess.run([sys.executable, TOOL, *args], capture_output=True, text=True, env=e, timeout=timeout)
    except subprocess.TimeoutExpired:
        return 124, f"TIMEOUT after {timeout} s"
    return p.returncode, p.stdout + p.stderr


def rows_of(path):
    return [l.split() for l in open(path).read().splitlines() if l and not l.startswith("#")]


def write(p, data, mode=None):
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, "wb" if isinstance(data, bytes) else "w") as f:
        f.write(data)
    if mode is not None:
        os.chmod(p, mode)


def check_rows(out):
    """--check output -> {cdhash: flags} (flags: gl=1, avd=2), None when it did not print an OK line"""
    if " row(s) OK" not in out:
        return None
    rows = {}
    for l in out.splitlines():
        if l.startswith("row "):
            _, cd, fams = l.split()
            rows[cd] = sum({"gl": 1, "avd": 2}[t] for t in fams.split(","))
    return rows


def file_rows(path):
    """the canonical file the tool wrote -> {cdhash: flags}"""
    out = {}
    for cd, fams in rows_of(path):
        out[cd] = sum({"gl": 1, "avd": 2}[t] for t in fams.split(","))
    return out


def main():
    tmp = tempfile.mkdtemp(prefix="uniq-vgpu-gl-trust-test-")
    try:
        check("tool present", os.path.isfile(TOOL), TOOL)
        check("real GL tar present", os.path.isfile(GL_TAR), GL_TAR)
        print("[TF-01 cdhash of the reviewed bundle]")
        a = os.path.join(tmp, "a.txt")
        rc, out = run(a, "--gl", GL_TAR)
        check("tar form rc 0", rc == 0, out)
        check("tar form row = pin, family gl", rc == 0 and rows_of(a) == [[PIN, "gl"]], out)
        d = os.path.join(tmp, "dir")
        os.makedirs(d)
        with tarfile.open(GL_TAR) as t:
            t.extractall(d, filter="data")
        gldir = os.path.join(d, "UniqVGPUGL.bundle")
        b = os.path.join(tmp, "b.txt")
        rc, out = run(b, "--gl", gldir)
        check("directory form = tar form", rc == 0 and rows_of(b) == [[PIN, "gl"]], out)

        print("[TF-02 format]")
        text = open(a).read() if os.path.isfile(a) else ""
        check("header comment first", text.startswith("# uniq-vgpu GL trust file"), text)
        old = os.path.join(tmp, "old.txt")
        write(old, "# earlier\n" + "b" * 40 + " gl\n" + "a" * 40 + " avd\n" + PIN + " avd\n")
        c = os.path.join(tmp, "c.txt")
        rc, out = run(c, "--gl", GL_TAR, "--keep", old)
        check("merge rc 0", rc == 0, out)
        check("sorted, one row per cdhash, families merged",
              rc == 0 and rows_of(c) == [[PIN, "avd,gl"], ["a" * 40, "avd"], ["b" * 40, "gl"]], rows_of(c) if rc == 0 else out)

        print("[TF-03 N -> {N, N+1} -> {N+1}]")
        n_only = os.path.join(tmp, "n.txt")
        write(n_only, "c" * 40 + " gl\n")
        both = os.path.join(tmp, "both.txt")
        rc, out = run(both, "--gl", GL_TAR, "--keep", n_only)
        check("{N, N+1}", rc == 0 and rows_of(both) == [[PIN, "gl"], ["c" * 40, "gl"]], out)
        rc, out = run(both, "--gl", GL_TAR)
        check("{N+1} after the rewrite", rc == 0 and rows_of(both) == [[PIN, "gl"]], out)

        print("[TF-04 refusals]")
        def refused(name, *args, out_path=None):
            target = out_path or os.path.join(tmp, f"r-{name}.txt")
            write(target, "untouched\n")
            rc, out = run(target, *args)
            check(f"{name}: refused", rc != 0, out)
            check(f"{name}: OUT untouched", open(target).read() == "untouched\n")
        nine = os.path.join(tmp, "nine.txt")
        write(nine, "".join(f"{i:040x} gl\n" for i in range(1, 9)))
        refused("nine rows", "--gl", GL_TAR, "--keep", nine)
        bad = os.path.join(tmp, "bad.txt")
        write(bad, "1234 gl\n")
        refused("short hash", "--keep", bad)
        fam = os.path.join(tmp, "fam.txt")
        write(fam, "d" * 40 + " metal\n")
        refused("unknown family", "--keep", fam)
        empty_tar = os.path.join(tmp, "empty.tar")
        with tarfile.open(empty_tar, "w") as t:
            info = tarfile.TarInfo("UniqVGPUGL.bundle/Contents/Info.plist")
            info.size = 0
            t.addfile(info)
        refused("tar without the executable", "--gl", empty_tar)
        refused("nothing to write")
        rc, out = run(a, "--check")
        check("--check accepts a written file", rc == 0, out)
        rc, out = run(nine, "--check")
        check("--check accepts 8 rows", rc == 0, out)
        write(nine, open(nine).read() + "e" * 40 + " gl\n")
        rc, out = run(nine, "--check")
        check("--check refuses 9 rows", rc != 0, out)

        tf05_grammar(tmp)
        tf06_inspection(tmp, gldir)
        tf07_archive(tmp, gldir)
        tf08_publication(tmp, gldir)
        print("[TF-09 the help names the Session's transport]")
        rc, out = run("--help")
        check("--help names QMU_GL_TRUST (the variable the Session reads) and no device argument gl_trust=",
              rc == 0 and "QMU_GL_TRUST" in out and "gl_trust=" not in out, out)
    finally:
        for root, dirs, _ in os.walk(tmp):
            for x in dirs:
                try:
                    os.chmod(os.path.join(root, x), 0o755)
                except OSError:
                    pass
        shutil.rmtree(tmp, ignore_errors=True)
    print(f"test_gl_trust_file: {PASS} passed, {FAIL} failed")
    return 1 if FAIL else 0


# ------------------------------------------------------------------ TF-05: one grammar with the Session
X = "c" * 40
Y = "d" * 40


def tf05_fixtures(fx):
    """(name, path, expected): expected = {cdhash: flags} in file order as a list of pairs, or None (refused).
    The expectations are read from QMetal qmu_host_channel.h parse_trust_text / load_trust_file (r3 68a4f64c0; the
    parser is unchanged since the ruling's 4d69c290f): LF ends a line, '#' a comment, TAB/CR/',' separate like SPACE,
    nothing else does; 40 hex of either case; families gl/avd lower case, none = gl; a repeat ORs into the first row;
    at most 8 cdhashes; a regular file of at most 65536 bytes."""
    P, U = PIN, PIN.upper()
    cases = [
        ("canonical", f"# header\n{P} gl\n{X} avd,gl\n", [(P, 1), (X, 3)]),
        ("bare-is-gl", f"{P}\n", [(P, 1)]),
        ("uppercase-hex", f"{U} gl\n", [(P, 1)]),
        ("crlf", f"{P} gl\r\n{X} avd\r\n", [(P, 1), (X, 2)]),
        ("tabs", f"\t{P}\tgl\tavd\t\n", [(P, 3)]),
        ("commas", f"{P},gl,,avd,\n{X} , avd\n", [(P, 3), (X, 2)]),
        ("space-families", f"{P} gl avd\n", [(P, 3)]),
        ("inline-comment", f"{P} avd # the AVD build\n# a comment\n   \n\n", [(P, 2)]),
        ("hash-glued-comment", f"{P}#gl\n", [(P, 1)]),
        ("no-final-newline", f"{P} avd", [(P, 2)]),
        ("repeat-ors-first", f"{X} gl\n{P} avd\n{U} gl\n", [(X, 1), (P, 3)]),
        ("non-utf8-comment", b"# \xff\xfe comment\n" + P.encode() + b"\n", [(P, 1)]),
        ("empty", "", []),
        ("comments-only", "# nothing served\n\n", []),
        ("eight-rows", "".join(f"{i:040x}\n" for i in range(1, 9)), [(f"{i:040x}", 1) for i in range(1, 9)]),
        ("nine-rows", "".join(f"{i:040x}\n" for i in range(1, 10)), None),
        ("nine-lines-eight-rows", "".join(f"{i:040x}\n" for i in range(1, 9)) + f"{1:040x} avd\n",
         [(f"{1:040x}", 3)] + [(f"{i:040x}", 1) for i in range(2, 9)]),
        ("vt-separator", f"{P}\x0bgl\n", None),
        ("ff-separator", f"{P} gl\x0c{X} gl\n", None),
        ("nbsp-separator", f"{P} gl\n".encode("utf-8"), None),
        ("u2028-separator", f"{P} gl {X} gl\n".encode("utf-8"), None),
        ("nel-separator", f"{P} gl\u0085{X} gl\n".encode("utf-8"), None),
        ("uppercase-family", f"{P} GL\n", None),
        ("unknown-family", f"{P} metal\n", None),
        ("short-39", f"{P[:39]} gl\n", None),
        ("long-41", f"{P}0 gl\n", None),
        ("non-hex", "g" * 40 + " gl\n", None),
        ("nul-byte", P.encode() + b"\x00 gl\n", None),
        ("0x-prefix", "0x" + P[:38] + " gl\n", None),
    ]
    out = []
    for name, data, exp in cases:
        p = os.path.join(fx, name)
        write(p, data if isinstance(data, bytes) else data.encode("latin-1"))
        out.append((name, p, exp))
    # the exact 64 KiB limit: 65536 bytes is admitted, 65537 is not (raw bytes, comments included)
    head = f"{P} gl\n".encode()
    for name, size, exp in (("limit-65536", 65536, [(P, 1)]), ("limit-65537", 65537, None)):
        p = os.path.join(fx, name)
        write(p, head + b"#" * (size - len(head) - 1) + b"\n")
        check(f"fixture {name} is {size} bytes", os.path.getsize(p) == size)
        out.append((name, p, exp))
    # non-regular files: the Session refuses them without reading (a FIFO must not block); a symlink to a regular file
    # is followed
    p = os.path.join(fx, "fifo")
    os.mkfifo(p)
    out.append(("fifo", p, None))
    p = os.path.join(fx, "directory")
    os.mkdir(p)
    out.append(("directory", p, None))
    p = os.path.join(fx, "symlink-to-regular")
    os.symlink(os.path.join(fx, "canonical"), p)
    out.append(("symlink-to-regular", p, [(PIN, 1), (X, 3)]))
    out.append(("missing", os.path.join(fx, "no-such-file"), None))
    return out


def build_oracle(tmp):
    src = os.path.join(HERE, "trust_grammar_oracle.cpp")
    if not QMETAL or not os.path.isfile(os.path.join(QMETAL, "src", "unified", "qmu_host_channel.h")):
        return None, f"UNIQVGPU_QMETAL_SRC={QMETAL!r} has no src/unified/qmu_host_channel.h"
    exe = os.path.join(tmp, "trust_grammar_oracle")
    cxx = os.environ.get("CXX") or shutil.which("c++") or shutil.which("g++")
    p = subprocess.run([cxx, "-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", "-I", os.path.join(QMETAL, "src"),
                        "-I", os.path.join(QMETAL, "include"), src, "-o", exe], capture_output=True, text=True)
    return (exe if p.returncode == 0 else None), p.stdout + p.stderr


def oracle_verdicts(exe, paths):
    p = subprocess.run([exe, *paths], capture_output=True, timeout=60)
    out = {}
    for line in p.stdout.decode("utf-8", "surrogateescape").split("\n"):   # one line per file: only LF ends one
        if not line:
            continue
        f = line.split("\t")
        if f[1] == "OK":
            rows = []
            if int(f[2]):
                for r in f[3].split(","):
                    cd, fl = r.split(":")
                    rows.append((cd, int(fl)))
            out[f[0]] = rows
        else:
            out[f[0]] = None
    return out


def tf05_grammar(tmp):
    print("[TF-05 one grammar: --check and --keep against the QMetal Session's load_trust_file]")
    fx = os.path.join(tmp, "grammar")
    os.makedirs(fx)
    cases = tf05_fixtures(fx)
    exe, log = build_oracle(tmp)
    check("oracle: trust_grammar_oracle.cpp builds against the QMetal Session header (-Werror)", exe is not None, log)
    if exe is None:
        return
    ver = oracle_verdicts(exe, [p for _, p, _ in cases])
    for name, p, exp in cases:
        got = ver.get(p, "absent")
        check(f"oracle {name}: the Session's verdict is the expectation read from qmu_host_channel.h", got == exp,
              f"oracle {got} expected {exp}")
        rc, out = run(p, "--check", timeout=20)
        mine = check_rows(out) if rc == 0 else None
        check(f"--check {name}: same verdict and rows as the Session", (rc == 0) == (got is not None)
              and (got is None or mine == dict(got)), f"rc={rc} rows={mine} session={got} {out}")
        o = os.path.join(fx, "out-" + name + ".txt")
        write(o, "predecessor\n")
        rc, out = run(o, "--keep", p, timeout=20)
        if got is None:
            check(f"--keep {name}: refused like the Session, OUT untouched",
                  rc != 0 and open(o).read() == "predecessor\n", f"rc={rc} {out}")
        else:
            wrote = ver2 = None
            if rc == 0:
                wrote = file_rows(o)
                ver2 = oracle_verdicts(exe, [o]).get(o)
            check(f"--keep {name}: accepted, the canonical rows equal the Session's (and the Session reads them back)",
                  rc == 0 and wrote == dict(got) and ver2 is not None and dict(ver2) == dict(got),
                  f"rc={rc} wrote={wrote} reread={ver2} session={got} {out}")


# ------------------------------------------------------------------ TF-06: qualified inspection
IPSW_DOUBLE = r"""#!/bin/sh
# TEST DOUBLE of ipsw (tests/uniq-vgpu/test_gl_trust_file.py TF-06 only): models exit status and output only
case "$MODE" in
  rc1)  printf '\tCDHash:      %s (computed)\n' "$H1"; echo "error: signature blob truncated" >&2; exit 1 ;;
  two)  printf '\tCDHash:      %s (computed)\n\tCDHash:      %s (computed)\n' "$H1" "$H2"; exit 0 ;;
  none) exit 0 ;;
esac
exit 64
"""


def tf06_inspection(tmp, gldir):
    print("[TF-06 a qualified inspection: exit 0, exactly one CDHash, a thin supported Mach-O]")
    dbl = os.path.join(tmp, "ipsw-tf06")
    write(dbl, IPSW_DOUBLE, 0o755)
    h1, h2 = "1" * 64, "2" * 64
    for mode, what in (("rc1", "ipsw exits 1 after printing a CDHash"), ("two", "ipsw prints two CDHash lines"),
                       ("none", "ipsw exits 0 and prints no CDHash")):
        o = os.path.join(tmp, f"tf06-{mode}.txt")
        write(o, "predecessor\n")
        rc, out = run(o, "--gl", gldir, env={"IPSW": dbl, "MODE": mode, "H1": h1, "H2": h2})
        check(f"{what}: refused, nothing published", rc != 0 and open(o).read() == "predecessor\n", f"rc={rc} {out}")
    for tag, payload, what in (
            ("fat", bytes.fromhex("cafebabe00000002") + b"\0" * 64, "a fat/universal executable"),
            ("elf", b"\x7fELF" + b"\0" * 60, "a non-Mach-O executable"),
            ("arm32", bytes.fromhex("cffaedfe0c000000") + b"\0" * 56, "a Mach-O for an unsupported CPU")):
        bd = os.path.join(tmp, "tf06-" + tag, "UniqVGPUGL.bundle")
        shutil.copytree(gldir, bd)
        write(os.path.join(bd, "Contents", "MacOS", "UniqVGPUGL"), payload, 0o755)
        o = os.path.join(tmp, f"tf06-{tag}.txt")
        write(o, "predecessor\n")
        rc, out = run(o, "--gl", bd)
        check(f"{what}: refused (no unambiguous supported identity), nothing published",
              rc != 0 and open(o).read() == "predecessor\n", f"rc={rc} {out}")


# ------------------------------------------------------------------ TF-07: one supported executable entry
def tf07_archive(tmp, gldir):
    print("[TF-07 archive / directory identity: one supported executable entry]")
    exe = "UniqVGPUGL.bundle/Contents/MacOS/UniqVGPUGL"
    junk = os.path.join(tmp, "tf07-junk")
    write(junk, b"\xcf\xfa\xed\xfe\x07\x00\x00\x01 other bytes the guest would stage", 0o755)

    def mk(tag, extra):
        p = os.path.join(tmp, f"tf07-{tag}.tar")
        with tarfile.open(p, "w") as t:
            t.add(gldir, arcname="UniqVGPUGL.bundle")
            extra(t)
        return p

    def add_file(t, name, src):
        ti = t.gettarinfo(src, arcname=name)
        with open(src, "rb") as f:
            t.addfile(ti, f)

    def add_link(t, name, target, kind=tarfile.SYMTYPE):
        ti = tarfile.TarInfo(name)
        ti.type, ti.linkname = kind, target
        t.addfile(ti)

    cases = [
        ("dup-dotslash", lambda t: add_file(t, "./" + exe, junk), "a second member ./<exe> with other bytes"),
        ("dup-slashes", lambda t: add_file(t, exe.replace("/MacOS/", "//MacOS/"), junk), "a second member <exe> with //"),
        ("dup-dotdir", lambda t: add_file(t, exe.replace("/MacOS/", "/./MacOS/"), junk), "a second member .../MacOS/./<exe>"),
        ("escape", lambda t: add_file(t, "../evil", junk), "a member escaping the extraction directory"),
        ("absolute", lambda t: add_file(t, "/tmp/evil", junk), "an absolute member"),
        ("outside", lambda t: add_file(t, "Other.bundle/x", junk), "a member outside UniqVGPUGL.bundle/"),
        ("symlink", lambda t: add_link(t, "UniqVGPUGL.bundle/Contents/Resources", "/etc"), "a symbolic link member"),
        ("hardlink", lambda t: add_link(t, "UniqVGPUGL.bundle/Contents/Hard", exe, tarfile.LNKTYPE), "a hard link member"),
    ]
    for tag, extra, what in cases:
        p = mk(tag, extra)
        o = os.path.join(tmp, f"tf07-{tag}.txt")
        write(o, "predecessor\n")
        rc, out = run(o, "--gl", p)
        check(f"tar with {what}: refused, nothing published", rc != 0 and open(o).read() == "predecessor\n",
              f"rc={rc} {out}")
    p = os.path.join(tmp, "tf07-exe-link.tar")
    with tarfile.open(p, "w") as t:
        for m in ("UniqVGPUGL.bundle", "UniqVGPUGL.bundle/Contents", "UniqVGPUGL.bundle/Contents/MacOS"):
            ti = tarfile.TarInfo(m)
            ti.type, ti.mode = tarfile.DIRTYPE, 0o755
            t.addfile(ti)
        add_link(t, exe, "/bin/true")
    o = os.path.join(tmp, "tf07-exe-link.txt")
    write(o, "predecessor\n")
    rc, out = run(o, "--gl", p)
    check("tar whose executable is a symbolic link: refused", rc != 0 and open(o).read() == "predecessor\n", out)
    bd = os.path.join(tmp, "tf07-dirlink", "UniqVGPUGL.bundle")
    shutil.copytree(gldir, bd)
    real = os.path.join(tmp, "tf07-dirlink", "real-exe")
    os.rename(os.path.join(bd, "Contents", "MacOS", "UniqVGPUGL"), real)
    os.symlink(real, os.path.join(bd, "Contents", "MacOS", "UniqVGPUGL"))
    o = os.path.join(tmp, "tf07-dirlink.txt")
    write(o, "predecessor\n")
    rc, out = run(o, "--gl", bd)
    check("directory whose executable is a symbolic link: refused (the packaged tar would hold a link)",
          rc != 0 and open(o).read() == "predecessor\n", out)


# ------------------------------------------------------------------ TF-08: publication
DELAY_IPSW = """#!/bin/sh
# TEST WRAPPER (tests/uniq-vgpu/test_gl_trust_file.py TF-08 only): delay, then the real ipsw
sleep "${DELAY:-1}"
exec "%s" "$@"
"""


def tf08_publication(tmp, gldir):
    print("[TF-08 publication: unique publish file, ordered read -> merge -> publish, complete versions]")
    d = os.path.join(tmp, "pub")
    os.makedirs(d)
    out = os.path.join(d, "trust.txt")
    victim = os.path.join(tmp, "victim.txt")
    write(victim, "victim bytes\n")
    os.symlink(victim, out + ".tmp")
    rc, o = run(out, "--gl", gldir)
    check("a planted OUT.tmp symlink is never written through (unique publish file)",
          rc == 0 and open(victim).read() == "victim bytes\n" and file_rows(out) == {PIN: 1}, o)
    if os.path.lexists(out + ".tmp"):
        os.unlink(out + ".tmp")
    if os.path.islink(out):          # a writer that renamed the planted link over OUT
        os.unlink(out)

    # two writers of one OUT, each --keep OUT: the second must read the first's result (no lost update)
    write(out, f"# predecessor\n{X} gl\n")
    avd = os.path.join(tmp, "pub-avd", "UVGAVD.bundle")
    shutil.copytree(gldir, avd)
    os.rename(os.path.join(avd, "Contents", "MacOS", "UniqVGPUGL"), os.path.join(avd, "Contents", "MacOS", "UVGAVD"))
    slow = os.path.join(tmp, "ipsw-slow")
    write(slow, DELAY_IPSW % REAL_IPSW, 0o755)
    e = dict(os.environ, IPSW=slow, DELAY="1")
    p1 = subprocess.Popen([sys.executable, TOOL, out, "--keep", out, "--gl", gldir], env=e,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    time.sleep(0.4)
    p2 = subprocess.Popen([sys.executable, TOOL, out, "--keep", out, "--avd", avd], env=e,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    o1, _ = p1.communicate(timeout=60)
    o2, _ = p2.communicate(timeout=60)
    check("two concurrent --keep writers of one OUT: both succeed and the result keeps the predecessor row and both "
          "additions", p1.returncode == 0 and p2.returncode == 0 and file_rows(out) == {X: 1, PIN: 3},
          f"{file_rows(out)} {o1} {o2}")

    # a reader holding the predecessor keeps it complete; a new open sees the complete successor (rename, new inode)
    before = open(out, "rb").read()
    held = open(out, "rb")
    ino = os.stat(out).st_ino
    rc, o = run(out, "--keep", out, "--gl", gldir)
    after = open(out, "rb").read()
    check("an open reader keeps the complete predecessor; a new reader sees the complete successor (atomic rename)",
          rc == 0 and held.read() == before and os.stat(out).st_ino != ino and after.startswith(b"# uniq-vgpu GL trust")
          and file_rows(out) == {X: 1, PIN: 3}, o)
    held.close()

    # a failed update leaves the predecessor byte-identical and no publish-file residue
    nine = os.path.join(tmp, "pub-nine.txt")
    write(nine, "".join(f"{i:040x} gl\n" for i in range(1, 9)))
    pre = open(out, "rb").read()
    rc, o = run(out, "--keep", out, "--keep", nine)
    residue = [f for f in os.listdir(d) if f not in ("trust.txt", ".trust.txt.lock")]
    check("a failed update (9 rows) leaves OUT byte-identical and no publish-file residue",
          rc != 0 and open(out, "rb").read() == pre and residue == [], f"rc={rc} residue={residue} {o}")
    if os.geteuid() != 0:
        os.chmod(d, 0o555)
        rc, o = run(out, "--gl", gldir)
        os.chmod(d, 0o755)
        residue = [f for f in os.listdir(d) if f not in ("trust.txt", ".trust.txt.lock")]
        check("an unwritable directory: refused, OUT byte-identical, no residue",
              rc != 0 and open(out, "rb").read() == pre and residue == [], f"rc={rc} residue={residue} {o}")
    else:
        print("  (root: the unwritable-directory case is not observable; skipped)")


if __name__ == "__main__":
    sys.exit(main())
