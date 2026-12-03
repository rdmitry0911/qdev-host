#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Off-host tests: bin/uniq-vgpu-gl-trust, the host GL trust file the QMetal Session serves as UQTL (UD1-W1 CH-f,
apple-virgl analysis/20261203-FIX-CANDIDATE-UD1-HOST-CHANNEL.md section 4 CH-1 "Host").

  UNIQVGPU_GL_TAR=<reviewed UniqVGPUGL.bundle.tar> python3 tests/uniq-vgpu/test_gl_trust_file.py

  TF-01 the cdhash of a real reviewed GL bundle (tar and directory forms) is gen-allow.sh's value: oracle = the
        apple-virgl gpugate_allow.h pin 8f1864f5bba88c957318c72577d36013c8aadfb2 of
        evidence/runs/hzbp-fwdcap-20261127/bundle/UniqVGPUGL.bundle.tar (ipsw CDHash, first 40 hex);
  TF-02 file format: header comment, rows '<40 hex> <families>' sorted, one row per cdhash (families merged), gl/avd
        tokens only;
  TF-03 --keep carries an earlier file's rows (N -> {N, N+1}); rewriting without it drops them ({N+1});
  TF-04 refusals (non-zero exit, OUT untouched): more than 8 rows, a malformed or uppercase hash, an unknown family, a
        tar without the executable, nothing to write; --check accepts a valid file and refuses an invalid one.
ipsw (IPSW env, PATH or /home/dima/bin/ipsw) is a real dependency, as in gen-allow.sh; no double.
"""
import os, shutil, subprocess, sys, tarfile, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
BIN_DIR = os.environ.get("UNIQVGPU_BIN_DIR") or os.path.abspath(os.path.join(HERE, "..", "..", "bin"))
TOOL = os.path.join(BIN_DIR, "uniq-vgpu-gl-trust")
GL_TAR = os.environ.get("UNIQVGPU_GL_TAR") or \
    "/srv/project/apple-virgl-wt-cursor-frame0/evidence/runs/hzbp-fwdcap-20261127/bundle/UniqVGPUGL.bundle.tar"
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


def run(*args):
    p = subprocess.run([sys.executable, TOOL, *args], capture_output=True, text=True)
    return p.returncode, p.stdout + p.stderr


def rows_of(path):
    return [l.split() for l in open(path).read().splitlines() if l and not l.startswith("#")]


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
        b = os.path.join(tmp, "b.txt")
        rc, out = run(b, "--gl", os.path.join(d, "UniqVGPUGL.bundle"))
        check("directory form = tar form", rc == 0 and rows_of(b) == [[PIN, "gl"]], out)

        print("[TF-02 format]")
        text = open(a).read() if os.path.isfile(a) else ""
        check("header comment first", text.startswith("# uniq-vgpu GL trust file"), text)
        old = os.path.join(tmp, "old.txt")
        with open(old, "w") as f:
            f.write("# earlier\n" + "b" * 40 + " gl\n" + "a" * 40 + " avd\n" + PIN + " avd\n")
        c = os.path.join(tmp, "c.txt")
        rc, out = run(c, "--gl", GL_TAR, "--keep", old)
        check("merge rc 0", rc == 0, out)
        check("sorted, one row per cdhash, families merged",
              rc == 0 and rows_of(c) == [[PIN, "avd,gl"], ["a" * 40, "avd"], ["b" * 40, "gl"]], rows_of(c) if rc == 0 else out)

        print("[TF-03 N -> {N, N+1} -> {N+1}]")
        n_only = os.path.join(tmp, "n.txt")
        with open(n_only, "w") as f:
            f.write("c" * 40 + " gl\n")
        both = os.path.join(tmp, "both.txt")
        rc, out = run(both, "--gl", GL_TAR, "--keep", n_only)
        check("{N, N+1}", rc == 0 and rows_of(both) == [[PIN, "gl"], ["c" * 40, "gl"]], out)
        rc, out = run(both, "--gl", GL_TAR)
        check("{N+1} after the rewrite", rc == 0 and rows_of(both) == [[PIN, "gl"]], out)

        print("[TF-04 refusals]")
        def refused(name, *args, out_path=None):
            target = out_path or os.path.join(tmp, f"r-{name}.txt")
            with open(target, "w") as f:
                f.write("untouched\n")
            rc, out = run(target, *args)
            check(f"{name}: refused", rc != 0, out)
            check(f"{name}: OUT untouched", open(target).read() == "untouched\n")
        nine = os.path.join(tmp, "nine.txt")
        with open(nine, "w") as f:
            f.write("".join(f"{i:040x} gl\n" for i in range(1, 9)))
        refused("nine rows", "--gl", GL_TAR, "--keep", nine)
        bad = os.path.join(tmp, "bad.txt")
        with open(bad, "w") as f:
            f.write("1234 gl\n")
        refused("short hash", "--keep", bad)
        upper = os.path.join(tmp, "upper.txt")
        with open(upper, "w") as f:
            f.write("A" * 40 + " gl\n")
        refused("uppercase hash", "--keep", upper)
        fam = os.path.join(tmp, "fam.txt")
        with open(fam, "w") as f:
            f.write("d" * 40 + " metal\n")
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
        with open(nine, "a") as f:
            f.write("e" * 40 + " gl\n")
        rc, out = run(nine, "--check")
        check("--check refuses 9 rows", rc != 0, out)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print(f"test_gl_trust_file: {PASS} passed, {FAIL} failed")
    return 1 if FAIL else 0


if __name__ == "__main__":
    sys.exit(main())
