#!/usr/bin/python3 -I
"""r9-red-green.py - L126 R9 (answers REWORK AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261211T202703Z): focused cases for its
three findings on production code.  RED = the filed R8 bytes (r8/l126-seq.sh 213a91b1, r8/l126-mon.py 339a8ae9),
GREEN = the R9 bytes (l126-seq.sh, l126-mon.py in this directory, or argv[1]).

F1  the live latch `ArmMon.live_check` on fixture arm directories: a CLOSED phase at 4.000 assertions per raise
    (ABS_RATE 3.0) whose end display receipt (disp-<phase>-end.json) is missing, evaluated just after its FIRST
    bracketing poll (3 s after the end mark).  The ArmMon instance is built without its constructor (no journal
    follower, no stats poller, no units: a boundary scope; the samples and polls are the fixture's, as the follower and
    poller would hold them); live_check itself is production code.  The sequence side (a failed phase-mark display read
    is a STOP before the next step) is exercised end to end by run-doubles-r9.sh (scenario endframe).
F2  the settings gate end to end below ssh: the sequence's own G_DSET text (extracted from each l126-seq.sh) runs in
    bash and in dash with pmset/defaults/ioreg replaced by shell functions that print a synthetic registry (boundary
    doubles: the guest's zsh, its BSD tools and the live registry format are not exercised), wrapped exactly as gssh
    wraps it (L126-BEGIN/END, rc).  R8: the body goes to r8 `l126-mon.py dset`.  R9: the sequence's own lockstate()
    (the 73 lines ported byte-identically from L117's l117-icons-arm.sh 1c747968, extracted from l126-seq.sh) runs on
    the body with the sequence's shell options under mawk (the stand's awk, 1.3.4 20250131 here too) and under gawk
    (the two records must be equal), and its record goes to `l126-mon.py dset --lock`.  The registry shapes are L117's
    doubles (its exact FAKE_LOCK values, rework 2) and desk inputs, and the root/rc variants of Codex's rulings
    (200435Z and 203149Z for L117, 202703Z for L126), including the two 203149Z bodies (crossed nested delimiters;
    the quoted user "dima ").
F3  `score` on a completed A1 arm with both cycles' receipts as the sequence writes them (sleep<c>-frame.json,
    sleep<c>-edge.json, wake<c>-pre-frame.json, wake<c>-edge.json, wake<c>.ok), then with one receipt missing and one
    failed.
RG = R8 shows the defect (RED), R9 the corrected outcome (GREEN).  G = R9 only (or both byte sets agree: premises).
No stand, guest, systemd, network or GPU.  Usage: r9-red-green.py [R9DIR]   rc 0 = every case as expected."""
import contextlib
import importlib.util
import io
import json
import os
import re
import subprocess
import sys
import tempfile
import threading
import types

sys.dont_write_bytecode = True
W = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
R9 = sys.argv[1] if len(sys.argv) > 1 else W
R8 = os.path.join(W, "r8")
TOP = os.path.realpath(tempfile.mkdtemp(prefix="l126rg9-"))
res = []


def load(path, name):
    s = importlib.util.spec_from_file_location(name, path)
    m = importlib.util.module_from_spec(s)
    s.loader.exec_module(m)
    return m


mon8 = load(os.path.join(R8, "l126-mon.py"), "mon8")
mon9 = load(os.path.join(R9, "l126-mon.py"), "mon9")


def case(fid, name, red, red_ev, green, green_ev):
    red, green = bool(red), bool(green)
    res.append(("RG", red and green))
    print(f"{'PASS' if red and green else 'FAIL'} RG {fid} {name}\n     R8 {'RED  ' if red else 'NOT RED'}: {red_ev}\n"
          f"     R9 {'GREEN' if green else 'NOT GREEN'}: {green_ev}")


def gcase(fid, name, green, ev):
    res.append(("G", bool(green)))
    print(f"{'PASS' if green else 'FAIL'} G  {fid} {name}\n     R9 {'GREEN' if green else 'NOT GREEN'}: {ev}")


def wr(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)
    return path


# ------------------------------------------------------------------------------------------------------------ F1
T0 = 1000.0


def arm(top, arm_name, phases, match_rate=1.0, a_disp="on"):
    """an arm directory: phases.tsv, samples.tsv (60 raises per second at the phase's rate), polls.tsv (every 5 s from
    2 s before the phase up to its FIRST poll after the end mark), disp-<phase>-begin.json and (if given) -end.json;
    display.tsv empty (no edge); plus A1's matched records for a B arm (rate match_rate, steady a_disp)"""
    d = os.path.join(top, arm_name)
    ph, sm, po = [], [], []
    n = a = 0
    for name, (b, e, rate, db, de) in phases.items():
        ph += [f"begin\t{name}\t{T0 + b - 0.5}", f"end\t{name}\t{T0 + e + 0.5}"]
        wr(os.path.join(d, f"disp-{name}-begin.json"), json.dumps({"ok": True, "state": db}))
        if de:
            wr(os.path.join(d, f"disp-{name}-end.json"), json.dumps({"ok": True, "state": de}))
        for s in range(b, e + 1):
            n += 60
            a += 60 * rate
            sm.append(f"{T0 + s}\t{n}\t{int(a)}\t0\t0\t0\t{n // 10}\t{n // 6}\t7")
        s = b - 2
        while True:
            po.append(f"{T0 + s}\t1\t7\tintx\t0\t{n}")
            if T0 + s >= T0 + e + 0.5:
                break
            s += 5
    wr(os.path.join(d, "phases.tsv"), "\n".join(ph) + "\n")
    wr(os.path.join(d, "samples.tsv"), "\n".join(sm) + "\n")
    wr(os.path.join(d, "polls.tsv"), "\n".join(sorted(po, key=lambda x: float(x.split("\t")[0]))) + "\n")
    wr(os.path.join(d, "display.tsv"), "")
    md = os.path.join(top, "A1m")
    for name in phases:
        wr(os.path.join(md, f"mon-{name}.json"), json.dumps({"valid": True, "rate": match_rate, "why": None, "display": {
            "begin": a_disp, "end": a_disp, "transitions": []}}))
    return d, md


def mon_on(mod, d, arm_name, md):
    m = object.__new__(mod.ArmMon)
    m.a = types.SimpleNamespace(arm=arm_name, match_dir=[md])
    m.d, m.lock, m.stopev, m.stop_why = d, threading.Lock(), threading.Event(), None
    m.samples, m.polls, m.jlost = mod.load_samples(d), mod.load_polls(d), []
    m.closed, m.matches, m.logf = {}, {}, io.StringIO()
    m.disp = []
    return m


def first_poll_t(m):
    return m.polls[-1][0] + 0.5            # "now": just after the phase's first bracketing poll


def f1():
    ph = {"burst1": (0, 100, 4.0, "on", None)}          # 4.000 assertions per raise, no end display receipt
    for armn in ("A1", "B1"):
        d8, md8 = arm(os.path.join(TOP, f"f1-{armn}-8"), armn, ph)
        d9, md9 = arm(os.path.join(TOP, f"f1-{armn}-9"), armn, ph)
        m8, m9 = mon_on(mon8, d8, armn, md8), mon_on(mon9, d9, armn, md9)
        t = first_poll_t(m9)
        e = T0 + 100.5
        m8.live_check(t)
        m9.live_check(t)
        # R8's own latch time: the display wait has expired (30 s after the end mark), same samples
        m8b = mon_on(mon8, d8, armn, md8)
        m8b.live_check(e + 30.5)
        case("F1", f"live latch, {armn}: a closed phase at 4.000 assertions per raise whose end display receipt is "
                   f"missing, at its first bracketing poll ({t - e:.1f} s after the end mark)",
             m8.stop_why is None and m8b.stop_why and "C2a absolute" in m8b.stop_why,
             f"no STOP at the first bracketing poll ({m8.stop_why!r}); it latches only after the display wait, at "
             f"end + 30.5 s: {m8b.stop_why!r}",
             m9.stop_why and m9.stop_why.startswith("C2a absolute (closed phase, at its bracketing poll): burst1 dA/dN 4.0")
             and os.path.exists(os.path.join(d9, "MON.STOP")),
             f"STOP {m9.stop_why!r}; MON.STOP written (the sequence's monchk/runstep reads it before its next step)")

    # the relative comparison still waits for the end display read (B1 at 1.6 x A1, under ABS_RATE)
    ph = {"idle1": (0, 100, 1.6, "on", None)}
    d9, md9 = arm(os.path.join(TOP, "f1-rel"), "B1", ph)
    m9 = mon_on(mon9, d9, "B1", md9)
    t = first_poll_t(m9)
    m9.live_check(t)
    pend = m9.stop_why is None and m9.closed.get("idle1", {}).get("rel_pending") is True
    wr(os.path.join(d9, "disp-idle1-end.json"), json.dumps({"ok": True, "state": "on"}))
    m9.live_check(t + 1)
    gcase("F1", "live latch, B1 at 1.6 x A1 (relative only): no STOP while the end display read is due (pending), the "
                "relative STOP once the steady end state is read (R8 (c) kept)",
          pend and m9.stop_why and m9.stop_why.startswith("C2a relative (closed phase"),
          f"pending before the read {pend}; after it: {m9.stop_why!r}")

    # MON.END: the pending relative comparison resolves now; the unresolved display leaves it unscored
    d9, md9 = arm(os.path.join(TOP, "f1-final"), "B1", ph)
    m9 = mon_on(mon9, d9, "B1", md9)
    m9.live_check(first_poll_t(m9), final=True)
    c = m9.closed.get("idle1", {})
    gcase("F1", "MON.END (final): a relative comparison whose end display is unresolved is recorded unscored, not "
                "passed and not a STOP",
          m9.stop_why is None and "rel_pending" not in c and str(c.get("rel_display", "")).startswith("unresolved"),
          f"closed record {c}")

    # an A arm has no relative rule: closed at the first bracketing poll, nothing pending
    ph = {"idle1": (0, 100, 1.0, "on", None)}
    d9, md9 = arm(os.path.join(TOP, "f1-a"), "A1", ph)
    m9 = mon_on(mon9, d9, "A1", md9)
    m9.live_check(first_poll_t(m9))
    c = m9.closed.get("idle1", {})
    gcase("F1", "an A arm's closed phase within the limit is scored at its first bracketing poll, with no display "
                "wait and nothing pending",
          m9.stop_why is None and c.get("valid") is True and "rel_pending" not in c, f"closed record {c}")


# ------------------------------------------------------------------------------------------------------------ F2
def gdset(seqf):
    m = re.search(r"^G_DSET='(.*)'$", open(seqf).read(), re.M)
    return m.group(1)


PMSET = "".join(x[3:] + "\n" for x in open(os.path.join(W, "tests", "doubles", "guest", "dset")).read().splitlines()
                if x.startswith("P| "))
PRE = ('l126_pmset(){ printf "%s" "$L126_PMSET"; }; '
       'l126_defaults(){ case "$*" in *autoLoginUserScreenLocked*) echo 1;; *) echo 0;; esac; }; '
       'l126_ioreg(){ printf "%s" "$L126_IOREG"; return "$L126_IORC"; }; ')


def reader(seqf, shell, ioreg_out, iorc=0):
    c = gdset(seqf).replace("/usr/sbin/ioreg", "l126_ioreg").replace("/usr/bin/pmset", "l126_pmset") \
        .replace("/usr/bin/defaults", "l126_defaults")
    wrapped = f"{PRE}printf 'L126-BEGIN %s\\n' 'dset'; ( {c}\n); r=$?; printf 'L126-END %s rc=%s\\n' 'dset' \"$r\""
    p = subprocess.run([shell, "-c", wrapped], capture_output=True, text=True, timeout=20,
                       env={"PATH": "/usr/bin:/bin", "L126_PMSET": PMSET, "L126_IOREG": ioreg_out, "L126_IORC": str(iorc)})
    L = p.stdout.splitlines()
    ok = p.returncode == 0 and L[:1] == ["L126-BEGIN dset"] and L[-1:] == ["L126-END dset rc=0"]
    return ok, "".join(x + "\n" for x in L[1:-1])


def ioreg(u, locked):
    L = ["+-o Root  <class IORegistryEntry, id 0x100000100, retain 31>", "  {",
         '    "IOKitBuildVersion" = "Darwin Kernel Version 25.2.0: synthetic double"']
    L += [f'    "IOConsoleLocked" = {locked}'] if locked is not None else []
    L += [f'    "IOConsoleUsers" = {u}'] if u is not None else []
    L += ['    "IORegistryPlanes" = {"IODeviceTree"="IODeviceTree","IOService"="IOService"}', "  }"]
    return "\n".join(L) + "\n"


# L117's lock shapes, the exact IOConsoleUsers values of its doubles (run-doubles-r5n.sh rework 2, FAKE_LOCK: no, yes,
# none, other, keyno, split, odd, trunc, two, otherfirst, crossed, userspace, nestedok, long; FAKE_CLOCK) plus the
# rework-2 desk inputs its request names (deep-crossed, a dictionary entry without a key, a name carrying
# " screen_locked=no ", key Yes without the root line) and the root/rc variants of Codex's rulings.
LS = '"kCGSSessionOnConsoleKey"=Yes,"kCGSSessionUserNameKey"="dima","kCGSessionLoginDoneKey"=Yes,"kCGSSessionUserIDKey"=501'
LSO = LS.replace('"dima"', '"other"')
PAD = "".join(f',"kCGSSessionPadKey{i}"="{i:040d}"' for i in range(1, 61))
INNER_OK, INNER_X = '({"b"=(1,2)})', '({"b"=(1,2}))'
U_ = {
    "no": "({" + LS + "})",
    "yes": "({" + LS + ',"CGSSessionScreenIsLocked"=Yes,"CGSSessionScreenLockedTime"=1797014956})',
    "other": "({" + LSO + "})",
    "keyno": "({" + LS + ',"CGSSessionScreenIsLocked"=No})',
    "split": '({"kCGSSessionUserNameKey"="dima","kCGSessionLoginDoneKey"=Yes,"kSCSecuritySessionID"=100008},'
             '{"kCGSSessionOnConsoleKey"=Yes,"kCGSSessionUserNameKey"="other","kCGSessionLoginDoneKey"=Yes})',
    "odd": "({" + LS + ',"CGSSessionScreenIsLocked"=1})',
    "trunc": "({" + LS + ',"kCGSSessionSystemSafeBoot"=No,"kCGSSessionAuditID"=10',
    "two": "({" + LS + '},{"kCGSSessionOnConsoleKey"=Yes,"kCGSSessionUserNameKey"="other","kCGSessionLoginDoneKey"=Yes})',
    "otherfirst": '({"kCGSSessionOnConsoleKey"=No,"kCGSSessionUserNameKey"="other","kCGSessionLoginDoneKey"=Yes},{' + LS + "})",
    "crossed": "({" + LS + ',"kCGSSessionPadKey"=({"a"=1)}})',
    "userspace": '({"kCGSSessionOnConsoleKey"=Yes,"kCGSSessionUserNameKey"="dima ","kCGSessionLoginDoneKey"=Yes,'
                 '"kCGSSessionUserIDKey"=501})',
    "nestedok": "({" + LS + ',"kCGSSessionPadKey"=({"a"=1},{"b"=(1,2),"c"=<00ff>}),"kCGSSessionE"=(),"kCGSSessionF"={}})',
    "long": "({" + LS + PAD + ',"CGSSessionScreenIsLocked"=Yes,"CGSSessionScreenLockedTime"=1797014956})',
    "deepcrossed": "({" + LS + ',"kCGSSessionPadKey"=({"a"=' + INNER_X + "})})",
    "deepok": "({" + LS + ',"kCGSSessionPadKey"=({"a"=' + INNER_OK + "})})",
    "nokey": "({" + LS + ",=Yes})",
    "inject": '({"kCGSSessionOnConsoleKey"=Yes,"kCGSSessionUserNameKey"="dima screen_locked=no ",'
              '"kCGSessionLoginDoneKey"=Yes,"kCGSSessionUserIDKey"=501})',
}
# name: (ioreg output, ioreg rc, R9 screen_locked, R8 rc (None = not compared), kind, what)
F2 = {
    "no": (ioreg(U_["no"], "No"), 0, "no", 0, "G", "L117 no: one console session (dima), key absent, IOConsoleLocked No"),
    "keyno": (ioreg(U_["keyno"], "No"), 0, "no", 0, "G", "L117 keyno: key No, IOConsoleLocked No"),
    "nestedok": (ioreg(U_["nestedok"], "No"), 0, "no", 0, "G", "L117 nestedok: the nested positive control"),
    "deepok": (ioreg(U_["deepok"], "No"), 0, "no", 0, "G", "deep nesting, every close of its own type (control)"),
    "otherfirst": (ioreg(U_["otherfirst"], "No"), 0, "no", None, "G",
                   "L117 otherfirst: another user's session first (not on console), then dima's on console"),
    "split": (ioreg(U_["split"], "No"), 0, "unknown", 0, "RG",
              "L117 split: dima's name in a session not on console, another user's session on console"),
    "odd": (ioreg(U_["odd"], "No"), 0, "unknown", 0, "RG", "L117 odd: lock key =1"),
    "trunc": (ioreg(U_["trunc"], "No"), 0, "unknown", 0, "RG", "L117 trunc: the value cut inside the dictionary"),
    "two": (ioreg(U_["two"], "No"), 0, "unknown", 0, "RG", "L117 two: two console sessions"),
    "long": (ioreg(U_["long"], "Yes"), 0, "yes", 0, "RG",
             "L117 long: locked, the key after > 3000 bytes of other keys (R8's reader cuts the line at 3000)"),
    "klock": (ioreg(U_["no"], "Yes"), 0, "yes", 0, "RG", "key absent, the kernel's IOConsoleLocked Yes"),
    "klmissing": (ioreg(U_["no"], None), 0, "unknown", 0, "RG", "no IOConsoleLocked line"),
    "klmaybe": (ioreg(U_["no"], "Maybe"), 0, "unknown", 0, "RG", "IOConsoleLocked Maybe"),
    "crossed": (ioreg(U_["crossed"], "No"), 0, "unknown", 0, "RG",
                "L117 crossed (Codex 203149Z body 1): a nested array and dictionary with crossed closers ({\"a\"=1)}"),
    "deepcrossed": (ioreg(U_["deepcrossed"], "No"), 0, "unknown", 0, "RG", "crossed closers three levels down"),
    "nokey": (ioreg(U_["nokey"], "No"), 0, "unknown", 0, "RG", "a dictionary entry without a key (,=Yes)"),
    "userspace": (ioreg(U_["userspace"], "No"), 0, "unknown", 3, "G",
                  "L117 userspace (Codex 203149Z body 2): the on-console user is the quoted \"dima \""),
    "inject": (ioreg(U_["inject"], "No"), 0, "unknown", 3, "G", "a user name carrying \" screen_locked=no \""),
    "other": (ioreg(U_["other"], "No"), 0, "unknown", 3, "G", "L117 other: another user on console"),
    "none": (ioreg(None, "No"), 0, "unknown", 3, "G", "L117 none: no IOConsoleUsers line"),
    "keyyes_noroot": (ioreg(U_["yes"], None), 0, "unknown", 3, "G",
                      "L117 yes without the root line (203149Z: unknown, not yes)"),
    "yes": (ioreg(U_["yes"], "Yes"), 0, "yes", 3, "G", "L117 yes: key Yes, IOConsoleLocked Yes"),
    "ioregfail": (ioreg(U_["no"], "No"), 1, "unknown", 3, "G", "ioreg rc 1"),
}
L117_ARM = "/srv/project/_l117_products/icons-ab/l117-icons-arm.R5n-1c747968.sh"    # L117's preserved rework-2 bytes
L117_SHA = "1c747968be0d1392da82d1b68148284c66d57de6160a7bd79e91d462d06ce9fc"


def witness(seqf):
    """the 73 ported lines (comment, lockparse, comment, lockstate) of a sequence file, or None"""
    L = open(seqf).read().splitlines(keepends=True)
    s = next((i for i, x in enumerate(L) if x.startswith("# R5n (ruling 200435Z finding 1; rework 2")), None)
    return None if s is None else "".join(L[s:s + 73])


def lockstate(seqf, awk, bodyf):
    """the sequence's own lockstate() on a body, under the given awk (mawk = the stand's), with the sequence's shell
    options (set -uo pipefail) and GUSER=dima"""
    prog = f'set -uo pipefail; GUSER=dima; awk(){{ command {awk} "$@"; }}\n{witness(seqf)}\nlockstate "$1"'
    p = subprocess.run(["bash", "-c", prog, "lockstate", bodyf], capture_output=True, text=True, timeout=20,
                       env={"PATH": "/usr/bin:/bin"})
    return p.stdout


def f2():
    s8, s9 = os.path.join(R8, "l126-seq.sh"), os.path.join(R9, "l126-seq.sh")
    g8, g9 = gdset(s8), gdset(s9)
    tail9 = g9.split("/usr/sbin/ioreg", 1)[1]
    case("F2", "the reader: ioreg -w0, every IOConsoleUsers and IOConsoleLocked line, no head/cut after the ioreg call",
         "-w0" not in g8 and "IOConsoleLocked" not in g8 and "cut -c1-3000" in g8,
         "ioreg -n Root -d1 (no -w0), the first IOConsoleUsers line cut at 3000 bytes, no IOConsoleLocked",
         tail9.startswith(" -w0 -n Root -d1 ") and "head" not in tail9 and "cut" not in tail9
         and tail9.count('/usr/bin/grep -o "\\"IOConsole') == 2 and tail9.endswith("; true"), f"...ioreg{tail9}")
    import hashlib
    ref = open(L117_ARM, "rb").read()
    refl = b"".join(ref.splitlines(keepends=True)[156:229]).decode()
    w9 = witness(s9)
    gcase("F2", "the ported witness is byte-identical to L117's lines 157-229 (l117-icons-arm.sh sha256 1c747968...)",
          hashlib.sha256(ref).hexdigest() == L117_SHA and w9 == refl and witness(s8) is None,
          f"L117 file sha256 {hashlib.sha256(ref).hexdigest()[:8]}...; 73 lines equal: {w9 == refl}; "
          f"sha256 of the block {hashlib.sha256(w9.encode()).hexdigest()[:16]}...")
    for n, (out, rc, want9, rc8, kind, what) in F2.items():
        r = {}
        for tag, seqf, mod in (("8", s8, os.path.join(R8, "l126-mon.py")), ("9", s9, os.path.join(R9, "l126-mon.py"))):
            for sh in ("bash", "dash"):
                ok, b = reader(seqf, sh, out, rc)
                bf = wr(os.path.join(TOP, "f2", f"{n}-{tag}-{sh}.body"), b)
                o = os.path.join(TOP, "f2", f"{n}-{tag}-{sh}.json")
                cmd = [sys.executable, "-I", mod, "dset", "--body", bf, "--guser", "dima", "--out", o]
                rec = rec2 = None
                if tag == "9":
                    rec, rec2 = lockstate(seqf, "mawk", bf), lockstate(seqf, "gawk", bf)
                    cmd += ["--lock", rec]
                p = subprocess.run(cmd, capture_output=True, text=True, timeout=30)
                j = mon9.rjson(o) or {}
                r[(tag, sh)] = (ok, p.returncode, j.get("screen_locked"), b, rec, rec2)
        same = r[("9", "bash")][1:] == r[("9", "dash")][1:] and r[("8", "bash")][1:] == r[("8", "dash")][1:]
        ok9 = all(r[("9", sh)][0] for sh in ("bash", "dash"))
        awkeq = r[("9", "bash")][4] == r[("9", "bash")][5]
        g = same and ok9 and awkeq and r[("9", "bash")][1] == (0 if want9 == "no" else 3) and r[("9", "bash")][2] == want9
        ev9 = (f"rc {r[('9', 'bash')][1]} screen_locked {r[('9', 'bash')][2]} (bash = dash: {same}; gssh END rc=0: "
               f"{ok9}; mawk = gawk: {awkeq}) [{r[('9', 'bash')][4]}]")
        ev8 = f"rc {r[('8', 'bash')][1]} screen_locked {r[('8', 'bash')][2]}"
        if kind == "RG":
            case("F2", f"{n}: {what}", r[("8", "bash")][1] == 0 and r[("8", "bash")][2] == "no",
                 ev8 + " (the gate passes: workload on a boot without a valid unlocked witness)", g, ev9)
        else:
            gcase("F2", f"{n}: {what}", g and (rc8 is None or r[("8", "bash")][1] == rc8),
                  ev9 + f"; R8 {ev8}" + ("" if rc8 is not None else " (R8 refused this unlocked state: the first "
                                                                    "session's user is taken)"))
    # the observation (coordinator, L117 R5n lockdiag): the reader's defaults stub reports autoLoginUserScreenLocked 1
    j = mon9.rjson(os.path.join(TOP, "f2", "no-9-bash.json")) or {}
    b = open(os.path.join(TOP, "f2", "no-9-bash.body")).read()
    gcase("F2", "observation: the boot read records loginwindow's autoLoginUserScreenLocked (rc, value); it is not a "
                "gate (the unlocked witness still passes with the key 1)",
          "autolock rc=0 value=[1]\n" in b and j.get("autologin_screen_locked") == {"rc": 0, "value": "1"}
          and j.get("ok") is True and "autoLoginUserScreenLocked" in gdset(s9) and "autoLogin" not in gdset(s8),
          f"body line 'autolock rc=0 value=[1]'; guest-dset autologin_screen_locked {j.get('autologin_screen_locked')}, "
          f"ok {j.get('ok')}")


# ------------------------------------------------------------------------------------------------------------ F3
def f3():
    def build(tag, drop=None, failed=None):
        ph = {"idle1": (0, 100, 1.0, "on", "on")}
        d, _ = arm(os.path.join(TOP, "f3", tag), "A1", ph)
        wr(os.path.join(d, "watch-stop.txt"), "2026-12-11T20:00:00Z watcher 4242: DISPOSITION=DISARMED synthetic\n")
        for c in ("1", "2"):
            recs = {f"sleep{c}-frame.json": {"ok": True, "state": "off", "reply": "ok 9 off"},
                    f"sleep{c}-edge.json": {"ok": True, "want": "off", "edge_t": T0 + 50, "since": T0 + 49},
                    f"wake{c}-pre-frame.json": {"ok": True, "state": "on"},
                    f"wake{c}-edge.json": {"ok": True, "want": "on", "edge_t": T0 + 60, "since": T0 + 59}}
            for f, j in recs.items():
                if f == drop:
                    continue
                if f == failed:
                    j = dict(j, ok=False, why="synthetic failure")
                wr(os.path.join(d, f), json.dumps(j))
            wr(os.path.join(d, f"wake{c}.ok"), "ok\n")
        return d

    def sc(mod, d):
        a = types.SimpleNamespace(arm="A1", armdir=d, match_dir=[], seqstop=os.path.join(d, "none"))
        with contextlib.redirect_stdout(io.StringIO()):
            mod.score(a)
        return mod.rjson(os.path.join(d, "score.json"))

    j8, j9 = sc(mon8, build("full8")), sc(mon9, build("full9"))
    w8, w9 = j8["wakes"]["1"], j9["wakes"]["1"]
    case("F3", "a complete arm: score.json carries each cycle's OFF/ON frame and edge receipts",
         w8.get("ok") is True and w8.get("sleep_evidence") is None and w8.get("wake_frame") is None
         and "sleep_edge" not in w8 and "wake_edge" not in w8,
         f"wakes.1 = ok {w8.get('ok')}, sleep_evidence {w8.get('sleep_evidence')}, wake_frame {w8.get('wake_frame')}, "
         f"no edge records (keys {sorted(w8)})",
         all(j9["wakes"][c]["ok"] and j9["wakes"][c]["sleep_frame"]["receipt"]["state"] == "off"
             and j9["wakes"][c]["sleep_edge"]["receipt"]["want"] == "off"
             and j9["wakes"][c]["wake_frame"]["receipt"]["state"] == "on"
             and j9["wakes"][c]["wake_edge"]["receipt"]["want"] == "on" for c in ("1", "2"))
         and j9["acceptance"]["part1_credit"] == "full",
         f"wakes.1 = {json.dumps({k: (v['file'] if isinstance(v, dict) and 'file' in v else v) for k, v in w9.items()})}; "
         f"part1_credit {j9['acceptance']['part1_credit']}")
    j8, j9 = sc(mon8, build("miss8", drop="sleep1-edge.json")), sc(mon9, build("miss9", drop="sleep1-edge.json"))
    case("F3", "sleep1-edge.json missing: unresolved, never credit",
         j8["acceptance"]["part1_credit"] == "full",
         f"part1_credit {j8['acceptance']['part1_credit']} (the missing receipt is not read)",
         j9["acceptance"]["part1_credit"].startswith("partial") and not j9["wakes"]["1"]["ok"]
         and j9["acceptance"]["outside_part1_acceptance"]["unresolved_sleep_wake"] == {
             "1": ["sleep1-edge.json: missing or unreadable"]},
         f"part1_credit {j9['acceptance']['part1_credit']}; unresolved "
         f"{j9['acceptance']['outside_part1_acceptance']['unresolved_sleep_wake']}")
    j9 = sc(mon9, build("fail9", failed="wake2-edge.json"))
    gcase("F3", "wake2-edge.json with ok false: unresolved, no full credit",
          j9["acceptance"]["part1_credit"].startswith("partial") and j9["wakes"]["1"]["ok"] and not j9["wakes"]["2"]["ok"],
          f"part1_credit {j9['acceptance']['part1_credit']}; wakes.2 unresolved {j9['wakes']['2']['unresolved']}")


f1()
f2()
f3()
rg = [ok for k, ok in res if k == "RG"]
g = [ok for k, ok in res if k == "G"]
print(f"SUMMARY RG {sum(rg)}/{len(rg)} G {sum(g)}/{len(g)}  (fixtures under {TOP})")
sys.exit(0 if all(ok for _, ok in res) else 1)
