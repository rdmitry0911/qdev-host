#!/usr/bin/python3 -I
"""r7-red-green.py - L126 R7: focused cases for ruling 174006Z findings 1-2 on production code.

F1 runs the sequences' own shell functions (extracted from the filed files, sourced by bash -c, stdout only): R6's
wquiesce and its arm-gate command (r6/l126-seq.sh bbe80345) against R7's wquiesce/wgate/wsnap (l126-seq.sh), on fixture
watcher directories with a stand-in process (`sleep`) as the watcher PID.  The unconfirmed-stop case overrides
`tstates` (a boundary stub: a thread that does not reach state T; the stub is the only non-production line).  F2 runs
the monitors' `pending` (R6 8d4ca41a vs R7) on L117 R5k's real W7 line (w7-exit.out line 53, read-only) followed by a
line in the shape the publisher writes.  W (display branch, G only): `final`'s per-phase display comparison.
RG = R6 shows the defect (RED), R7 the corrected outcome (GREEN); G = R7 only.
No stand, guest, systemd, network or GPU.  Usage: r7-red-green.py [R7DIR]   rc 0 = every case as expected."""
import contextlib
import importlib.util
import io
import json
import os
import re
import subprocess
import sys
import tempfile
import types

sys.dont_write_bytecode = True
W = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
R7 = sys.argv[1] if len(sys.argv) > 1 else W
R6 = os.path.join(W, "r6")
R5K = "/srv/project/_l117_receipts/icons-r5k-window-20261211/w7-exit.out"
TOP = os.path.realpath(tempfile.mkdtemp(prefix="l126rg7-"))
E79 = "E7909CCD-3EDA-4B54-8958-D03CE351AC39"
RID = "restart-20261211T154416Z-1230148"
res = []


def load(path, name):
    s = importlib.util.spec_from_file_location(name, path)
    m = importlib.util.module_from_spec(s)
    s.loader.exec_module(m)
    return m


mon6 = load(os.path.join(R6, "l126-mon.py"), "mon6")
mon7 = load(os.path.join(R7, "l126-mon.py"), "mon7")


def case(fid, name, red, red_ev, green, green_ev):
    red, green = bool(red), bool(green)
    res.append(("RG", red and green))
    print(f"{'PASS' if red and green else 'FAIL'} RG {fid} {name}\n     R6 {'RED  ' if red else 'NOT RED'}: {red_ev}\n"
          f"     R7 {'GREEN' if green else 'NOT GREEN'}: {green_ev}")


def gcase(fid, name, green, ev):
    res.append(("G", bool(green)))
    print(f"{'PASS' if green else 'FAIL'} G  {fid} {name}\n     R7 {'GREEN' if green else 'NOT GREEN'}: {ev}")


def wr(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)
    return path


def fn(seq, name):
    """the text of one shell function of a sequence file"""
    with open(seq) as f:
        t = f.read()
    m = re.search(rf"^{name}\(\)\{{.*?(?=^\S)", t, re.S | re.M)
    return m.group(0)


def r6gate():
    """R6's arm gate after cleanup, as filed (the `step 10 c` command text)"""
    with open(os.path.join(R6, "l126-seq.sh")) as f:
        t = f.read()
    return re.search(r'^  step 10 c "(\[ ! -e \$A/INTX-WATCH\.marker \][^"]*)"$', t, re.M).group(1)


COMMON = ("ts", "slog", "pstate", "alive", "tstates", "wfired")
F6 = COMMON + ("wquiesce",)
F7 = COMMON + ("wterm", "wrec", "wdisp", "wquiesce", "wgate", "wsnap")


def run(ver, armdir, body, drain=0, stub=""):
    seq = os.path.join(R6 if ver == 6 else R7, "l126-seq.sh")
    funcs = "\n".join(fn(seq, n) for n in (F6 if ver == 6 else F7))
    p = subprocess.Popen(["sleep", "300"])
    try:
        env = dict(os.environ, A=armdir, P=str(p.pid), L126_WDRAIN=str(drain), SEQLOG=os.path.join(armdir, "seq.log"),
                   DRY="0", PH="arm", ARG="A1")
        r = subprocess.run(["bash", "-c", f"set -u\n{funcs}\n{stub}\n{body}"], env=env, capture_output=True, text=True,
                           timeout=120)
    finally:
        p.kill()
        p.wait()
    return r.stdout + r.stderr


def fixture(tag, log_trigger=False, trigger_txt=False, triggered=None, done=False):
    a = os.path.join(TOP, "f1", tag)
    d = os.path.join(a, "intx-watch")
    log = "2026-12-11T17:00:00Z start vm=102 qemu_pid=1 qdev_host_pid=2 unit=qdev-host-device@102-gpu0r intid=37\n"
    if log_trigger:
        log += "2026-12-11T17:00:05Z TRIGGER T2-vgic-level-stuck: INTID 37 L or A set\n"
    if done:
        log += "2026-12-11T17:00:09Z snapshot done in 4.0 s: LEVEL STUCK: x\n"
    wr(os.path.join(d, "watch.log"), log)
    if trigger_txt:
        wr(os.path.join(d, "trigger.txt"), "2026-12-11T17:00:05Z T2-vgic-level-stuck\nINTID 37\n")
    if triggered is not None:
        wr(os.path.join(d, "TRIGGERED"), triggered)
    wr(os.path.join(a, "own-watch"), "l126-iw-102-A1.service inv0 0\n")
    return a


Q6 = 'wquiesce "$A/own-watch" "$P"; echo "RECORD: $(tail -n 1 "$A/watch-stop.txt")"; ' \
     'if eval "$G6"; then echo "GATE=0 (arm credit)"; else echo "GATE=1"; fi'
Q7 = 'wquiesce "$A/own-watch" "$P"; echo "RECORD: $(tail -n 1 "$A/watch-stop.txt")"; ' \
     'g=$(wgate "$A"); echo "GATE=$? $g"; echo "SNAP:"; wsnap "$A"'


def both(tag, drain=0, stub="", **kw):
    a6, a7 = fixture(tag + "-r6", **kw), fixture(tag + "-r7", **kw)
    o6 = run(6, a6, f"G6='{r6gate()}'\n" + Q6, drain, stub)
    o7 = run(7, a7, Q7, drain, stub)
    return o6, o7


def rec(o):
    m = re.search(r"^RECORD: (.*)$", o, re.M)
    return m.group(1)[21:200] if m else f"<no record> {o[-200:]}"


def gate(o):
    m = re.search(r"^GATE=(\d)(.*)$", o, re.M)
    return (int(m.group(1)), m.group(2).strip()[:160]) if m else (None, o[-200:])


def f1():
    # (a) a trigger that has reached only watch.log, at the permitted zero-second drain bound
    o6, o7 = both("logonly", drain=0, log_trigger=True)
    g6, g7 = gate(o6), gate(o7)
    case("F1", "a logged TRIGGER line only (no trigger.txt yet), drain bound 0 s: no arm credit",
         g6[0] == 0, f"gate rc {g6[0]} (credited); record [{rec(o6)}]",
         g7[0] == 1 and "FIRED_PARTIAL" in g7[1] and "logged trigger lines: 1" in o7,
         f"gate rc {g7[0]}: {g7[1]}; inventory 'logged trigger lines: 1'")
    # (b) a stop that cannot be confirmed (a thread never reaches state T: boundary stub of tstates)
    o6, o7 = both("unconf", drain=0, stub="tstates(){ echo 'S T'; }")
    g6, g7 = gate(o6), gate(o7)
    case("F1", "an unconfirmed stop (a thread not in state T), no trigger seen: no arm credit",
         g6[0] == 0 and "NOT confirmed disarmed" in o6, f"gate rc {g6[0]} (credited); record [{rec(o6)}]",
         g7[0] == 1 and "UNCONFIRMED" in g7[1] and "\nlogged trigger lines: 0\n" in o7
         and "\nlogged trigger lines: 0\n0\n" not in o7, f"gate rc {g7[0]}: {g7[1]}; inventory 'logged trigger lines: 0'")
    # (c) an incomplete terminal: TRIGGERED exists with zero bytes (opened, not yet written), drain bound 3 s
    o6, o7 = both("emptyterm", drain=3, log_trigger=True, trigger_txt=True, triggered="")
    g7 = gate(o7)
    case("F1", "a zero-byte TRIGGERED (opened, not written) is not the terminal: the drain continues to its bound, "
               "the result is partial",
         re.search(r"TRIGGERED present after [01] s", o6), f"record [{rec(o6)}]",
         "DISPOSITION=FIRED_PARTIAL" in o7 and "TRIGGERED incomplete: 0 bytes" in o7 and "drain bound 3 s reached" in o7
         and "terminal: INCOMPLETE (TRIGGERED 0 bytes)" in o7 and g7[0] == 1,
         f"record [{rec(o7)}]; inventory 'terminal: INCOMPLETE (TRIGGERED 0 bytes)'; gate rc {g7[0]}")
    # G: a partial TRIGGERED line (no newline, cut mid-line) is incomplete too
    o7 = run(7, fixture("partterm-r7", log_trigger=True, trigger_txt=True,
                        triggered="2026-12-11T17:00:09Z INTX-WATCH TRIGGERED vm=102 T2"), Q7, 1)
    gcase("F1", "a partial TRIGGERED line (cut, no newline) is an incomplete terminal", "FIRED_PARTIAL" in o7
          and "TRIGGERED incomplete" in o7, f"record [{rec(o7)}]")
    # G: the complete terminal: FIRED_TERMINAL, and still no arm credit (it fired)
    full = "2026-12-11T17:00:09Z INTX-WATCH TRIGGERED vm=102 T2-vgic-level-stuck hint=LEVEL STUCK snapshot=/root/x/intx-watch\n"
    o7 = run(7, fixture("fullterm-r7", log_trigger=True, trigger_txt=True, triggered=full, done=True), Q7, 3)
    g7 = gate(o7)
    gcase("F1", "the complete terminal (TRIGGERED line + snapshot done) is FIRED_TERMINAL; no arm credit",
          "DISPOSITION=FIRED_TERMINAL" in o7 and "terminal: COMPLETE" in o7 and g7[0] == 1, f"record [{rec(o7)}]; gate rc {g7[0]}")
    # G: a clean watcher: DISARMED and credited; a trigger artifact appearing after the DISARMED record: no credit
    a = fixture("clean-r7")
    o7 = run(7, a, Q7, 0)
    g7 = gate(o7)
    o7b = run(7, a, 'printf "2026-12-11T17:01:00Z TRIGGER late: x\\n" >> "$A/intx-watch/watch.log"; g=$(wgate "$A"); echo "GATE=$? $g"')
    g7b = gate(o7b)
    gcase("F1", "a clean watcher is DISARMED (credit); a TRIGGER line appearing after that record withdraws the credit",
          "DISPOSITION=DISARMED" in o7 and g7[0] == 0 and g7b[0] == 1, f"gate {g7[0]} then {g7b[0]}: {g7b[1]}")
    a = fixture("norec-r7")
    o7 = run(7, a, 'g=$(wgate "$A"); echo "GATE=$? $g"')
    g7 = gate(o7)
    gcase("F1", "no cleanup record: no arm credit (NONE)", g7[0] == 1 and "NONE" in g7[1], f"gate rc {g7[0]}: {g7[1]}")


def f1_final():
    ad = os.path.join(TOP, "f1final", "arms")
    pd = os.path.join(TOP, "f1final", "phase")
    os.makedirs(pd, exist_ok=True)
    for x in ("A1", "B1", "A2", "B2"):
        wr(os.path.join(ad, x, "score.json"), json.dumps({"stop": {"stopped": False}, "acceptance": {"c2a_violations": []},
                                                          "phases": {}}))
        wr(os.path.join(pd, f"arm-{x}.done"), "")
        k = "FIRED_PARTIAL" if x == "B1" else "DISARMED"
        wr(os.path.join(ad, x, "watch-stop.txt"), f"2026-12-11T17:00:00Z watcher 42: DISPOSITION={k} fixture\n")
    a = types.SimpleNamespace(ad=ad, pd=pd, seqstop=os.path.join(pd, "none1"), panelstop=os.path.join(pd, "none2"))
    with contextlib.redirect_stdout(io.StringIO()):
        mon7.final(a)
    c3 = json.load(open(os.path.join(ad, "final.json")))["c3"]
    gcase("F1", "final withholds C3 for an arm whose cleanup is not DISARMED (B1 FIRED_PARTIAL)",
          c3["result"] == "INCONCLUSIVE" and "'B1': 'FIRED_PARTIAL'" in c3["why"], f"{c3['result']}: {c3['why'][-80:]}")


def w_final():
    """R7 (W): final's per-phase display comparison (G: no R6 counterpart)"""
    ad = os.path.join(TOP, "wfinal", "arms")
    pd = os.path.join(TOP, "wfinal", "phase")
    os.makedirs(pd, exist_ok=True)
    for x in ("A1", "B1", "A2", "B2"):
        ph = {}
        for n in ("burst1", "idle1", "sleep1", "idle2", "postwake1", "burst2"):
            st = ("on", "on") if (n == "idle2" and x == "B1") else ("off", "off")
            ph[n] = {"valid": True, "dN": 1000, "dcpu_ticks": 100,
                     "display": {"begin": st[0], "end": st[1], "transitions": []}}
        ph["sleep1"]["display"] = {"begin": "off", "end": "off", "transitions": []}
        if x == "A2":
            ph["postwake1"]["display"]["end"] = None                    # a failed read at the end mark
        if x == "B2":
            ph["burst2"]["display"]["transitions"] = ["1.0 on", "2.0 off"]   # a wake and sleep inside the phase
        wr(os.path.join(ad, x, "score.json"), json.dumps({"stop": {"stopped": False}, "acceptance": {"c2a_violations": []},
                                                          "phases": ph}))
        wr(os.path.join(ad, x, "watch-stop.txt"), "2026-12-11T17:00:00Z watcher 42: DISPOSITION=DISARMED fixture\n")
        wr(os.path.join(pd, f"arm-{x}.done"), "")
    a = types.SimpleNamespace(ad=ad, pd=pd, seqstop=os.path.join(pd, "none1"), panelstop=os.path.join(pd, "none2"))
    with contextlib.redirect_stdout(io.StringIO()):
        mon7.final(a)
    c3 = json.load(open(os.path.join(ad, "final.json")))["c3"]
    ex = c3.get("display_excluded", {})
    gcase("W", "final: a phase enters C3 only with a steady display (begin = end, no transition) of the same state in "
               "all four arms",
          c3.get("common_phases") == ["burst1", "idle1", "sleep1"] and set(ex) == {"idle2", "postwake1", "burst2"}
          and ex["idle2"]["B1"] == "on" and ex["idle2"]["A1"] == "off" and ex["postwake1"]["A2"] == "off/None/0 transitions"
          and ex["burst2"]["B2"] == "off/off/2 transitions" and c3.get("display_states") == {"burst1": "off", "idle1": "off",
                                                                                            "sleep1": "off"},
          f"common {c3.get('common_phases')}; excluded {ex}")


def pend(m, ss, name):
    out = os.path.join(TOP, "f2", name)
    with contextlib.redirect_stdout(io.StringIO()):
        rc = m.pending(types.SimpleNamespace(ss=ss, out=out))
    return rc, m.rjson(out) or {}


def f2():
    r5k = open(R5K, errors="replace").read().splitlines()[52]
    assert f"bootuuid={E79}" in r5k and RID in r5k
    new = "restart-20261211T180000Z-777"
    unk = (f"2026-12-11T18:05:00Z L126 INTx control stop handoff (exit attempt /root/uvg/l126/phase/join-exit-x.txt): "
           f"VM 102 hard-stop obligations: prior obligation UNKNOWN: the S0 pending record /root/uvg/l126/prior-pending.json "
           f"is unreadable or not ok after the claim; every obligation of the earlier handoffs stays pending; Exit VM 102 "
           f"terminal: confirmed by the controller terminal line of {new} [t restart: done; {new} stop record "
           f"[not submitted]]. PENDING BOOT CHECK: the first authorized VM 102 boot after this must, before any workload, "
           f"capture a bounded console witness")
    ss = [wr(os.path.join(TOP, "f2", f"ss{i}.txt"), f"{r5k}\n{unk}\n") for i in (1, 2)]
    r6, j6 = pend(mon6, ss, "p6.json")
    r7, j7 = pend(mon7, ss, "p7.json")
    case("F2", "UNKNOWN prior obligation + a joined clean exit terminal naming a RID, after the real R5k line, in both "
               "handoffs",
         r6 == 0 and j6.get("restart_ids") == [new] and not j6.get("prior_bootuuids"),
         f"rc {r6}: pending {j6.get('pending')} rids {j6.get('restart_ids')} boots {j6.get('prior_bootuuids')} "
         f"(the {RID} / E7909CCD obligation is gone)",
         r7 == 3 and "names no restart ID" in j7.get("why", ""), f"rc {r7}: {j7.get('why', '')[:150]}")
    for tag, entry in (("UNATTRIBUTED", "arm B1 restart UNATTRIBUTED: stop record [none] => hard stop unknown;"),
                       ("UNJOINED", "UNJOINED controller call (restart): hard stop unknown;")):
        line = unk.replace("prior obligation UNKNOWN: the S0 pending record /root/uvg/l126/prior-pending.json is "
                           "unreadable or not ok after the claim; every obligation of the earlier handoffs stays pending;",
                           entry)
        s = [wr(os.path.join(TOP, "f2", f"{tag}{i}.txt"), f"{r5k}\n{line}\n") for i in (1, 2)]
        r7, j7 = pend(mon7, s, f"p7-{tag}.json")
        gcase("F2", f"an {tag} entry beside a RID is refused too", r7 == 3 and "names no restart ID" in j7.get("why", ""),
              f"rc {r7}: {j7.get('why', '')[:120]}")
    s = [ss[0], wr(os.path.join(TOP, "f2", "onesided.txt"), f"{r5k}\n")]
    r7, j7 = pend(mon7, s, "p7-onesided.json")
    gcase("F2", "UNKNOWN in one handoff only is refused as such (either handoff)",
          r7 == 3 and "names no restart ID" in j7.get("why", ""), f"rc {r7}: {j7.get('why', '')[:120]}")
    rcn = (f"2026-12-11T18:20:00Z coordinator reconciliation of both handoffs: PENDING BOOT CHECK for {RID} "
           f"(pre-stop boot bootuuid={E79}); the UNKNOWN entry of 18:05:00Z restated")
    s = [wr(os.path.join(TOP, "f2", f"rcn{i}.txt"), f"{r5k}\n{unk}\n{rcn}\n") for i in (1, 2)]
    r7, j7 = pend(mon7, s, "p7-rcn.json")
    gcase("F2", "after a reconciliation line in both handoffs the next S0 reads the restated obligation",
          r7 == 0 and j7.get("restart_ids") == [RID] and j7.get("prior_bootuuids") == [E79],
          f"rc {r7}: rids {j7.get('restart_ids')} boots {j7.get('prior_bootuuids')}")
    s = [wr(os.path.join(TOP, "f2", f"keep{i}.txt"), f"{r5k}\n") for i in (1, 2)]
    r7, j7 = pend(mon7, s, "p7-keep.json")
    gcase("F2", "the R5k obligation alone still reads as pending (RID 154416Z, boot E7909CCD): no regression",
          r7 == 0 and j7.get("restart_ids") == [RID] and j7.get("prior_bootuuids") == [E79], f"rc {r7}")


f1()
f1_final()
w_final()
f2()
bad = [r for r in res if not r[1]]
print(f"SUMMARY cases={len(res)} RG={sum(1 for r in res if r[0] == 'RG')} G={sum(1 for r in res if r[0] == 'G')} "
      f"fail={len(bad)} (temp {TOP} kept)")
sys.exit(1 if bad else 0)
