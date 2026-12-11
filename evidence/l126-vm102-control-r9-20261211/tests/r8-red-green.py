#!/usr/bin/python3 -I
"""r8-red-green.py - L126 R8 (the addendum to ALLOW 185927Z): focused cases for fold-ins (c), (d) and the unreadable
display file on production code; (a) and (b) are sequence steps, exercised end to end by run-doubles-r8.sh.

(c) runs the monitors' `score` and the live latch `ArmMon.live_check` (R7 r7/l126-mon.py 6958a905 vs R8 l126-mon.py) on
fixture arm directories: a B1 arm whose phases run at 1.6 x the matched A1 rate (REL_RATE 1.5) with a display state
that differs from A1's (idle1: B on, A off) or changes inside the phase (postwake1).  The ArmMon instance is built
without its constructor (no journal follower, no stats poller, no units: a boundary scope; the samples and polls are
the fixture's, as the follower and poller would hold them); live_check itself is production code.
(d) the follower's edge classification on the plugin's repeated-sleep line (uniq-vgpu.c pvg_display_sleep, 3188f8e
line 1370: "display 0 asleep (front %d%s)" with ", already asleep"): R7's follower writes an edge for every DISP_RE
match; R8's disp_edge.  U = a missing display.tsv in `score` (ruling 185927Z condition 4: "an unreadable transition
file can look empty to the scorer").  G = R8 only: the relative rule still applies to a steady equal display; dedge;
dset (the owner-settings parser, on the doubles' synthetic fixtures; R7 has no settings read).
RG = R7 shows the defect (RED), R8 the corrected outcome (GREEN).
No stand, guest, systemd, network or GPU.  Usage: r8-red-green.py [R8DIR]   rc 0 = every case as expected."""
import contextlib
import importlib.util
import io
import json
import os
import sys
import tempfile
import threading
import types

sys.dont_write_bytecode = True
W = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
R8 = sys.argv[1] if len(sys.argv) > 1 else W
R7 = os.path.join(W, "r7")
TOP = os.path.realpath(tempfile.mkdtemp(prefix="l126rg8-"))
res = []


def load(path, name):
    s = importlib.util.spec_from_file_location(name, path)
    m = importlib.util.module_from_spec(s)
    s.loader.exec_module(m)
    return m


mon7 = load(os.path.join(R7, "l126-mon.py"), "mon7")
mon8 = load(os.path.join(R8, "l126-mon.py"), "mon8")


def case(fid, name, red, red_ev, green, green_ev):
    red, green = bool(red), bool(green)
    res.append(("RG", red and green))
    print(f"{'PASS' if red and green else 'FAIL'} RG {fid} {name}\n     R7 {'RED  ' if red else 'NOT RED'}: {red_ev}\n"
          f"     R8 {'GREEN' if green else 'NOT GREEN'}: {green_ev}")


def gcase(fid, name, green, ev):
    res.append(("G", bool(green)))
    print(f"{'PASS' if green else 'FAIL'} G  {fid} {name}\n     R8 {'GREEN' if green else 'NOT GREEN'}: {ev}")


def wr(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)
    return path


T0 = 1000.0
# phase name -> (begin offset, end offset or None, B rate, B display begin, end, edges inside [(offset, state)])
PH = {
    "idle1": (0, 100, 1.6, "on", "on", []),              # steady ON in B; A1 steady OFF: unequal regimes
    "postwake1": (110, 210, 1.6, "on", "off", [(140, "off")]),   # B re-sleeps inside the phase: not steady
    "sleep1": (220, 320, 1.6, "off", "off", []),         # steady OFF in both: the relative rule applies (fail)
    "sleep2": (330, 430, 1.2, "off", "off", []),         # steady OFF in both, within the limit (pass)
}
A_DISP = {"idle1": "off", "postwake1": "on", "sleep1": "off", "sleep2": "off"}


def amatch(top):
    """A1's matched records (score's mon-<phase>.json), rate 1.0, with A1's steady display"""
    d = os.path.join(top, "A1")
    for n, st in A_DISP.items():
        wr(os.path.join(d, f"mon-{n}.json"), json.dumps({"valid": True, "rate": 1.0, "why": None,
                                                         "display": {"begin": st, "end": st, "transitions": []}}))
    return d


def barm(top, phases, open_last=False, with_dt=True):
    """a B1 arm directory: phases.tsv, samples.tsv (60 raises per second at the phase's rate), polls.tsv (every 5 s,
    one INTx generation), disp-<phase>-<begin|end>.json, display.tsv (the follower's edges)"""
    d = os.path.join(top, "B1")
    ph, sm, po, dt = [], [], [], []
    n = a = 0
    names = list(phases)
    for i, name in enumerate(names):
        b, e, rate, db, de, edges = PH[name]
        last = open_last and i == len(names) - 1
        ph.append(f"begin\t{name}\t{T0 + b - 0.5}")
        if not last:
            ph.append(f"end\t{name}\t{T0 + e + 0.5}")
        wr(os.path.join(d, f"disp-{name}-begin.json"), json.dumps({"ok": True, "state": db}))
        if not last:
            wr(os.path.join(d, f"disp-{name}-end.json"), json.dumps({"ok": True, "state": de}))
        for s in range(b, e + 1):
            n += 60
            a += 60 * rate
            sm.append(f"{T0 + s}\t{n}\t{int(a)}\t0\t0\t0\t{n // 10}\t{n // 6}\t7")
        for s in range(b - 2, e + 8, 5):       # a poll before the first and after the last sample of the phase
            po.append(f"{T0 + s}\t1\t7\tintx\t0\t{n}")
        dt += [f"{T0 + x:.6f}\t{st}" for x, st in edges]
    wr(os.path.join(d, "phases.tsv"), "\n".join(ph) + "\n")
    wr(os.path.join(d, "samples.tsv"), "\n".join(sm) + "\n")
    wr(os.path.join(d, "polls.tsv"), "\n".join(sorted(po, key=lambda x: float(x.split("\t")[0]))) + "\n")
    if with_dt:
        wr(os.path.join(d, "display.tsv"), "".join(x + "\n" for x in dt))
    return d


def score(mod, tag, **kw):
    top = os.path.join(TOP, tag)
    md = amatch(top)
    d = barm(top, PH, **kw)
    a = types.SimpleNamespace(arm="B1", armdir=d, match_dir=[md], seqstop=os.path.join(top, "none"))
    with contextlib.redirect_stdout(io.StringIO()):
        mod.score(a)
    return {n: mod.rjson(os.path.join(d, f"mon-{n}.json")) or {} for n in PH}


def rel(r):
    x = r.get("rel") or {}
    return f"{x.get('result')}" + (f" ({x.get('why')})" if x.get("why") else "")


def c_score():
    s7, s8 = score(mon7, "c7"), score(mon8, "c8")
    case("C", "score: B1 idle1 at 1.6 x A1 with a steady display of ANOTHER state (B on, A off)",
         s7["idle1"].get("rel", {}).get("result") == "fail",
         f"rel {rel(s7['idle1'])}: a C2a relative violation across two display regimes",
         s8["idle1"].get("rel", {}).get("result") == "unscored" and "A1: display off" in s8["idle1"]["rel"].get("why", ""),
         f"rel {rel(s8['idle1'])}")
    case("C", "score: B1 postwake1 at 1.6 x A1 with a display edge inside the phase (re-sleep)",
         s7["postwake1"].get("rel", {}).get("result") == "fail",
         f"rel {rel(s7['postwake1'])}; display {s7['postwake1'].get('display')}",
         s8["postwake1"].get("rel", {}).get("result") == "unscored"
         and "not steady" in s8["postwake1"]["rel"].get("why", ""), f"rel {rel(s8['postwake1'])}")
    gcase("C", "score: the relative rule still applies to a steady display equal to A1's (sleep1 1.6 x: fail; "
               "sleep2 1.2 x: pass)",
          s8["sleep1"].get("rel", {}).get("result") == "fail" and s8["sleep2"].get("rel", {}).get("result") == "pass"
          and s8["sleep1"]["rel_match"]["arm"] == "A1",
          f"sleep1 rel {rel(s8['sleep1'])} ratio {s8['sleep1'].get('rel', {}).get('ratio')}; sleep2 rel {rel(s8['sleep2'])}")


def live(mod, tag, phases, open_last):
    top = os.path.join(TOP, tag)
    md = amatch(top)
    d = barm(top, phases, open_last=open_last)
    m = object.__new__(mod.ArmMon)
    m.a = types.SimpleNamespace(arm="B1", match_dir=[md])
    m.d, m.lock, m.stopev, m.stop_why = d, threading.Lock(), threading.Event(), None
    m.samples, m.polls, m.jlost = mod.load_samples(d), mod.load_polls(d), []
    m.closed, m.matches, m.logf = {}, {}, io.StringIO()
    m.disp = [(float(t), s) for t, s in mod.load_tsv(os.path.join(d, "display.tsv"))]    # R8's live edge list
    t = max(m.samples[-1][0], m.polls[-1][0]) + 0.5      # "now": just after the latest poll
    m.live_check(t)
    return m.stop_why


def c_live():
    o7, o8 = live(mon7, "l7", ["idle1"], True), live(mon8, "l8", ["idle1"], True)
    case("C", "live latch: the OPEN B1 phase idle1 at 1.6 x A1, steady ON against A1's steady OFF",
         o7 and "C2a relative (open phase)" in o7, f"STOP {o7!r}",
         o8 is None, f"no STOP ({o8!r})")
    o7, o8 = live(mon7, "l7c", ["postwake1"], False), live(mon8, "l8c", ["postwake1"], False)
    case("C", "live latch: the CLOSED B1 phase postwake1 at 1.6 x A1 with a re-sleep inside",
         o7 and "C2a relative (closed phase" in o7, f"STOP {o7!r}",
         o8 is None, f"no STOP ({o8!r})")
    o8 = live(mon8, "l8s", ["sleep1"], False)
    gcase("C", "live latch: a closed steady-OFF phase at 1.6 x A1's steady OFF is still a relative STOP",
          o8 and "C2a relative (closed phase" in o8, f"STOP {o8!r}")


def d_edge():
    rep = ("Dec 11 18:55:12 stand qdev-host[4242]: [uniq-vgpu-ml] display_sleep: display 0 asleep (front 2, already "
           "asleep): scanout disabled until the wake")
    real = [("[uniq-vgpu-ml] display_sleep: display 0 asleep (front 1): scanout disabled until the wake", "off"),
            ("[uniq-vgpu-ml] display_sleep: display 0 awake (mode 2880x1800, front 1): scanout enabled again", "on"),
            ("[uniq-vgpu-ml] display_sleep: display 0 awake (device reset)", "on"),
            ("[uniq-vgpu-ml] raise_irq #60: intx asserts=51 reasserts=6 held=0 suppressed=0", None)]
    m7 = mon7.DISP_RE.search(rep)
    e7 = None if not m7 else ("off" if m7.group(1) == "asleep" else "on")    # R7's follower: dm -> off|on, written
    case("D", "the plugin's repeated-sleep line (', already asleep') is no display edge",
         e7 == "off", f"R7 follower (DISP_RE match -> display.tsv row): {e7!r}: a phase containing it is not steady",
         mon8.disp_edge(rep) is None, f"disp_edge -> {mon8.disp_edge(rep)!r}")
    got = [(mon8.disp_edge(x), w) for x, w in real]
    gcase("D", "disp_edge keeps every real edge shape of the plugin (asleep, awake after a wake, awake after a reset)",
          all(g == w for g, w in got), f"{got}")


def u_missing():
    s7, s8 = score(mon7, "u7", with_dt=False), score(mon8, "u8", with_dt=False)
    t7, t8 = s7["sleep2"].get("display", {}), s8["sleep2"].get("display", {})
    case("U", "score with display.tsv missing: unresolved display coverage, not an empty edge list",
         t7.get("transitions") == [], f"sleep2 display {t7} (counts as steady)",
         t8.get("transitions") is None and mon8.dsteady(t8) is None, f"sleep2 display {t8} (not steady: excluded)")


def g_dedge():
    d = os.path.join(TOP, "dedge")
    wr(os.path.join(d, "display.tsv"), "100.000000\toff\n130.000000\ton\n160.000000\toff\n")

    def run(state, since, out):
        with contextlib.redirect_stdout(io.StringIO()):
            rc = mon8.dedge(types.SimpleNamespace(armdir=d, state=state, since=since, out=os.path.join(d, out)))
        return rc, mon8.rjson(os.path.join(d, out)) or {}

    r1 = run("on", 120.0, "w.json")        # the wake edge, then the listener-free re-sleep 30 s later
    r2 = run("off", 165.0, "s.json")       # no edge after the call
    r3 = run("on", 131.0, "w2.json")       # the only on edge precedes the call
    wr(os.path.join(d, "bad", "display.tsv"), "100.0\tasleep\n")
    with contextlib.redirect_stdout(io.StringIO()):
        r4 = mon8.dedge(types.SimpleNamespace(armdir=os.path.join(d, "bad"), state="off", since=50.0,
                                              out=os.path.join(d, "b.json")))
    gcase("A", "dedge: an edge to the state at or after the call passes (a later re-sleep does not undo it); no edge "
               "after the call, an edge before it, or a malformed file fails",
          r1[0] == 0 and r1[1].get("edge_t") == 130.0 and r2[0] == 3 and r3[0] == 3 and r4 == 3,
          f"wake {r1[0]} edge_t {r1[1].get('edge_t')}; sleep-none {r2[0]}; before-call {r3[0]}; malformed {r4}")


def g_dset():
    """R8 (b): the settings parser on the doubles' fixtures (guest/dset, guest-dset/*: synthetic bodies in L117 R5n's
    SETREAD output shape) and two derived bodies (another console user; a second pmset profile line)"""
    D = os.path.join(W, "tests", "doubles")
    base = open(os.path.join(D, "guest", "dset")).read()
    bodies = {"ok": base,
              "sleep10": open(os.path.join(D, "guest-dset", "sleep10")).read(),
              "idlenone": open(os.path.join(D, "guest-dset", "idlenone")).read(),
              "locked": open(os.path.join(D, "guest-dset", "locked")).read(),
              "otheruser": base.replace('"kCGSSessionUserNameKey"="dima"', '"kCGSSessionUserNameKey"="admin"'),
              "twoprofiles": base.replace("P|  womp                 1\n",
                                          "P|  womp                 1\nP| Battery Power:\nP|  displaysleep         2\n"),
              "ioregfail": base.replace("ioreg rc=0", "ioreg rc=1")}
    out = {}
    for k, v in bodies.items():
        f = wr(os.path.join(TOP, "dset", f"{k}.body"), v)
        o = os.path.join(TOP, "dset", f"{k}.json")
        with contextlib.redirect_stdout(io.StringIO()):
            rc = mon8.dset(types.SimpleNamespace(body=f, guser="dima", out=o))
        out[k] = (rc, (mon8.rjson(o) or {}).get("why", "ok"))
    exp = {"ok": (0, "ok"), "sleep10": (3, "idle display sleep is not off"), "idlenone": (3, "idleTime is not 0"),
           "locked": (3, "screen_locked yes"), "otheruser": (3, "screen_locked unknown"),
           "twoprofiles": (3, "displaysleep [0, 2]"), "ioregfail": (3, "screen_locked unknown")}
    gcase("B", "dset: the owner's settings pass only with every displaysleep 0, idleTime [0] and dima's console session "
               "unlocked; each missing setting, another console user, a second non-zero profile or a failed ioreg fails",
          all(out[k][0] == e[0] and e[1] in out[k][1] for k, e in exp.items()),
          "; ".join(f"{k} rc {out[k][0]} [{out[k][1][:70]}]" for k in exp))


c_score()
c_live()
g_dset()
d_edge()
u_missing()
g_dedge()
rg = [ok for k, ok in res if k == "RG"]
g = [ok for k, ok in res if k == "G"]
print(f"SUMMARY RG {sum(rg)}/{len(rg)} G {sum(g)}/{len(g)}  (fixtures under {TOP})")
sys.exit(0 if all(ok for _, ok in res) else 1)
