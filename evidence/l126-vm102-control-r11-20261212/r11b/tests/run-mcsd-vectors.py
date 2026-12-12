#!/usr/bin/env python3
"""run-mcsd-vectors.py OLD_MON NEW_MON FIXDIR WORKDIR - L126 R11 addendum 4: the shared spec's vectors V1-V9
(SPEC-G-SANDBOX-MCSD-APFS-PROPS.txt 998af264, section 5) against l126-mon.py `disklog`, the old monitor (81cf303d) and
the new one.  The vector bodies are built here from the shared fixture bytes (r11a2 7744cf98, r11a1 0924c2ad) by the
spec's edits (the first managedcorespotlightd entry that fits); every run uses fresh output paths in WORKDIR (the
monitor writes its classes and json write-once).  Expected (spec): V1 V2 V7 PASS; V3 V4 V5 V6 V8 V9 STOP.  Prints one
line per (monitor, vector) and a summary; exit 0 only when the new monitor matches every expectation and the old one
gives V1 RED.  Read-only on the fixtures; writes only under WORKDIR."""
import hashlib, json, os, subprocess, sys

OLD, NEW, FIX, WD = sys.argv[1:5]
A2, A1 = os.path.join(FIX, "r11a2-A1-disklog.body"), os.path.join(FIX, "r11a1-A1-disklog.body")
PIN = {A2: "7744cf98e9731cf923b0670a368f2433049ccfc9b7b6b5406545ee5f499a85da",
       A1: "0924c2ad2e3bc7706cecc68a5d9f2d675d95cec70fc497fcf4a2ceb12c9a31fc"}
for p, h in PIN.items():
    assert hashlib.sha256(open(p, "rb").read()).hexdigest() == h, f"fixture {p} is not at its pin"
TAG = "managedcorespotlightd"


def lines(p):
    return open(p).read().split("\n")


def first(L, cond):
    for i, x in enumerate(L):
        if TAG in x and cond(x):
            return i
    raise SystemExit(f"no entry fits {cond}")


def edit(L, cond, old, new):
    L = list(L); i = first(L, cond); assert old in L[i]; L[i] = L[i].replace(old, new, 1); return L


def insert_after(L, cond, extra):
    L = list(L); i = first(L, cond); L.insert(i + 1, extra); return L


def append(L, extra):
    L = list(L); j = len(L) - 1 if L and L[-1] == "" else len(L); L.insert(j, extra); return L


a2, a1 = lines(A2), lines(A1)
TS = "2026-12-12 09:52:02.950"
V = {
    "V1": (a2, "PASS"),
    "V2": (a1, "PASS"),
    "V3": (edit(a2, lambda x: "property:Removable" in x, "property:Removable", "property:BSD Name"), "STOP"),
    "V4": (edit(a2, lambda x: "iokit-get-properties" in x, "iokit-get-properties", "file-read-data"), "STOP"),
    "V5": (append(a2, f"{TS} E  kernel[0:261a] [com.apple.sandbox.reporting:violation] Sandbox: mds_stores(412) deny(1) "
                      "iokit-get-properties iokit-class:AppleAPFSVolume property:Removable"), "STOP"),
    "V6": (insert_after(a2, lambda x: True, "    (continued) an extra line joined to this entry"), "STOP"),
    "V7": (edit(a2, lambda x: "deny(1)" in x, "deny(1)", "deny(2)"), "PASS"),
    "V8": (append(a2, f"{TS} Df kernel[0:261a] (apfs) fsck_apfs: started on disk3s1"), "STOP"),
    "V9": (edit(a2, lambda x: "kernel[0:" in x, "kernel[0:", "kernel[5:"), "STOP"),
}
os.makedirs(WD, exist_ok=True)
fails, res = [], {}
for mname, mon in (("old", OLD), ("new", NEW)):
    msha = hashlib.sha256(open(mon, "rb").read()).hexdigest()
    for v, (L, exp) in V.items():
        d = os.path.join(WD, f"{mname}-{v}"); os.makedirs(d, exist_ok=False)
        b = os.path.join(d, "disklog.body"); open(b, "w").write("\n".join(L))
        r = subprocess.run(["python3", "-I", mon, "disklog", "--body", b, "--hardstop", "no", "--since", "1797061596",
                            "--gnow-epoch", "1797061967", "--classes-out", os.path.join(d, "classes.txt"),
                            "--out", os.path.join(d, "disklog.json")], capture_output=True, text=True, timeout=60)
        j = json.load(open(os.path.join(d, "disklog.json")))
        got = "PASS" if r.returncode == 0 and j.get("ok") else "STOP"
        left = len(j.get("new_classes", []))
        mc = j.get("mcsd")
        res[(mname, v)] = got
        line = (f"{mname} {msha[:8]} {v}: {got} (rc {r.returncode}; entries {j.get('entries')}, classes "
                f"{j.get('classes')}, new left {left}, body sha {hashlib.sha256(open(b, 'rb').read()).hexdigest()[:8]}"
                f"{', mcsd ' + json.dumps(mc) if mc is not None else ''})")
        if mname == "new":
            ok = got == exp
            line += f"  expected {exp}: {'OK' if ok else 'MISMATCH'}"
            if not ok:
                fails.append(v)
        print(line)
v1_red = res[("old", "V1")] == "STOP"
print(f"SUMMARY new: {9 - len(fails)}/9 as the spec expects{' (mismatch: ' + ' '.join(fails) + ')' if fails else ''}; "
      f"old V1 {'RED (STOP)' if v1_red else 'NOT RED'}")
sys.exit(0 if not fails and v1_red else 1)
