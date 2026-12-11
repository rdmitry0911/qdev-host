#!/usr/bin/python3 -I
"""r4-red-green.py - L126 R4: monitor-level cases for ruling 110108Z findings 1, 2, 4 and 5 (the sequence-level cases
are scenarios of run-doubles-r4.sh, run on the R3 bytes for RED and on the R4 bytes for GREEN).

RG cases run the R3 code path as filed (r3/l126-mon.py 25e28da1 imported; r3/l126-seq.sh f618e43b functions sourced)
and expect the defect (RED), then the R4 code path on the same input and expect the corrected outcome (GREEN).
G cases exercise R4 modes that have no R3 code path (gstate, disklog, pending, logcount --gnow: R3's argparse has no
such mode/option); their RED is the sequence-level scenario named in the case.  Doubles from tests/doubles (ssh) only;
no stand, guest, systemd, network or GPU.  Usage: r4-red-green.py [R4DIR]   rc 0 = every case as expected."""
import importlib.util
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import types

sys.dont_write_bytecode = True
W = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
R4 = sys.argv[1] if len(sys.argv) > 1 else W
R3 = os.path.join(W, "r3")
D = os.path.join(W, "tests", "doubles")
TOP = os.path.realpath(tempfile.mkdtemp(prefix="l126rg4-"))
KILL, res = [], []


def load(path, name):
    s = importlib.util.spec_from_file_location(name, path)
    m = importlib.util.module_from_spec(s)
    s.loader.exec_module(m)
    return m


mon3 = load(os.path.join(R3, "l126-mon.py"), "mon3")
mon4 = load(os.path.join(R4, "l126-mon.py"), "mon4")


def case(fid, name, red, red_ev, green, green_ev):
    red, green = bool(red), bool(green)
    ok = red and green
    res.append(("RG", ok))
    print(f"{'PASS' if ok else 'FAIL'} RG {fid} {name}\n     R3 {'RED  ' if red else 'NOT RED'}: {red_ev}\n"
          f"     R4 {'GREEN' if green else 'NOT GREEN'}: {green_ev}")


def gcase(fid, name, green, ev, red_where):
    res.append(("G", bool(green)))
    print(f"{'PASS' if green else 'FAIL'} G  {fid} {name}\n     R4 {'GREEN' if green else 'NOT GREEN'}: {ev}\n"
          f"     R3: {red_where}")


def wr(path, text, mode="w"):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, mode) as f:
        f.write(text)


def ns(**kw):
    return types.SimpleNamespace(**kw)


def quiet(fn, a):
    """run a monitor mode with its stdout captured; returns (rc, the out record or None)"""
    import contextlib
    import io
    with contextlib.redirect_stdout(io.StringIO()):
        rc = fn(a)
    return rc, (mon4.rjson(a.out) if getattr(a, "out", None) else None)


# ======================================================================================================= finding 1
def f1():
    """the monitor's guest probe: R3 = gssh's `timeout` (its own process group) + os.killpg(probe); R4 = timeout
    --foreground (stays in the probe's group and session) + killsess(probe session).  Both gssh functions are sourced
    from the filed sequences and run against the ssh double, the probe hanging in the guest call."""
    out = {}
    for tag, src, kill in (("R3", os.path.join(R3, "l126-seq.sh"), lambda p: os.killpg(p, signal.SIGKILL)),
                           ("R4", os.path.join(R4, "l126-seq.sh"), lambda p: mon4.killsess(p))):
        T = os.path.join(TOP, "f1-" + tag)
        S, K, A = os.path.join(T, "st"), os.path.join(T, "K"), os.path.join(T, "A")
        for d in (os.path.join(S, "guest"), os.path.join(A, "g"), K, os.path.join(T, "path")):
            os.makedirs(d, exist_ok=True)
        shutil.copy(os.path.join(D, "ssh"), os.path.join(T, "path", "ssh"))
        os.chmod(os.path.join(T, "path", "ssh"), 0o755)
        wr(os.path.join(S, "hostkey.line"), "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIL126test\n")
        wr(os.path.join(K, "guest.known_hosts"), "10.99.0.131 ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIL126test\n")
        wr(os.path.join(S, "guest", "tprobe"), "GNOW=@GNOW@\nTimestamp\n")
        wr(os.path.join(S, "guest", "tprobe.delay"), "30\n")
        s = open(src).read()
        consts = f"K={K}\nGKEY={T}/gkey\nLANED={T}; UST={T}/ust\n"      # the filed block stays; these override
        s = s.replace("\n# ==== end host constants", "\n" + consts + "# ==== end host constants", 1)
        wr(os.path.join(T, "defs.sh"), s.split("\ncase $PH in")[0] + "\nkhcheck(){ return 0; }\n")
        env = dict(os.environ, PATH=os.path.join(T, "path") + ":" + os.environ["PATH"], DBL_ST=S, DBL_K=K)
        p = subprocess.Popen(["bash", "-c", f"source {T}/defs.sh; A={A}; gssh tprobe-7 40 'true'"], env=env,
                             start_new_session=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        KILL.append(p)
        for _ in range(100):
            if os.path.exists(os.path.join(S, "ssh-pids.log")):
                break
            time.sleep(0.05)
        time.sleep(0.5)
        sp = int(open(os.path.join(S, "ssh-pids.log")).read().split()[1])
        kill(p.pid)
        p.wait()
        time.sleep(0.5)
        alive = os.path.exists(f"/proc/{sp}") and mon4.proc_stat(sp) is not None and \
            open(f"/proc/{sp}/stat").read().rsplit(")", 1)[1].split()[0] != "Z"
        out[tag] = (sp, alive)
        if alive:
            try:
                os.kill(sp, signal.SIGKILL)
            except OSError:
                pass
    case("F1", "a cancelled live probe leaves no ssh client (the monitor's guest subprocess)",
         out["R3"][1], f"R3 killpg(probe): the ssh client {out['R3'][0]} still runs (timeout moved it to its own group)",
         not out["R4"][1], f"R4 killsess(probe session): ssh client {out['R4'][0]} gone")


# ======================================================================================================= finding 2
def phase_files(d, rate):
    """one closed phase burst1 [100, 110] with nine raise samples (dN 8000) at dA/dN = rate, bracketed by two polls"""
    os.makedirs(d, exist_ok=True)
    wr(os.path.join(d, "phases.tsv"), "begin\tburst1\t100.0\nend\tburst1\t110.0\n")
    S = [(100.0 + i, 1000 * i, int(1000 * i * rate), 0, 0, 0, None, i, "1") for i in range(1, 10)]
    P = [(100.5, True, "1", "intx", "0", 10), (109.5, True, "1", "intx", "0", 20)]
    wr(os.path.join(d, "samples.tsv"), "".join("\t".join("NA" if x is None else str(x) for x in r) + "\n" for r in S))
    wr(os.path.join(d, "polls.tsv"), "".join("\t".join(str(int(x)) if isinstance(x, bool) else str(x) for x in r) + "\n"
                                             for r in P))
    return S, P


def f2():
    # (a) the closed phase's first valid result is a violation: R3 checks only an open phase live
    got = {}
    for tag, m in (("R3", mon3), ("R4", mon4)):
        d = os.path.join(TOP, "f2live-" + tag)
        S, P = phase_files(d, 5.0)
        am = m.ArmMon(ns(armdir=d, arm="A1", qpid=1, match_dir=None))
        am.samples, am.polls = list(S), list(P)
        am.live_check(200.0)
        got[tag] = am.stop_why
    case("F2", "a C2a violation first visible when its phase closes is latched live",
         got["R3"] is None, "R3 live_check: no STOP (the closed burst1 window, dA/dN 5.0 > 3.0, is never evaluated live)",
         got["R4"] is not None and "closed phase" in got["R4"], f"R4 STOP: {got['R4']}")
    # (b) the offline scorer's rc on that confirmed violation
    rc = {}
    for tag, m in (("R3", mon3), ("R4", mon4)):
        d = os.path.join(TOP, "f2score-" + tag)
        phase_files(d, 5.0)
        rc[tag], _ = quiet(m.score, ns(armdir=d, arm="A1", match_dir=None, seqstop=os.path.join(d, "L126.STOP")))
    case("F2", "score exits nonzero on a confirmed C2a violation", rc["R3"] == 0, f"R3 score rc {rc['R3']}",
         rc["R4"] == 4, f"R4 score rc {rc['R4']} (FAIL: confirmed C2a violation)")
    # (c) final: C3 only over completed arms without STOP
    def arms(name, stopped_b2=False, done=("A1", "B1", "A2", "B2"), latch=False):
        ad, pd = os.path.join(TOP, name, "arms"), os.path.join(TOP, name, "phase")
        os.makedirs(pd, exist_ok=True)
        for x in ("A1", "B1", "A2", "B2"):
            sc = {"stop": {"stopped": stopped_b2 and x == "B2"}, "acceptance": {"c2a_violations": []},
                  "phases": {f"p{i}": {"valid": True, "dN": 1000, "dcpu_ticks": 100} for i in range(8)}}
            wr(os.path.join(ad, x, "score.json"), json.dumps(sc))
        for x in done:
            wr(os.path.join(pd, f"arm-{x}.done"), "done\n")
        st = os.path.join(TOP, name, "L126.STOP")
        if latch:
            wr(st, "2026-12-11T12:00:00Z seq arm B2: monitor STOP after score.json\n")
        return ad, pd, st
    for label, kw in (("a STOP latched after B2's score file exists", dict(latch=True, done=("A1", "B1", "A2"))),
                      ("B2 has a score but no completion record", dict(done=("A1", "B1", "A2"))),
                      ("B2's score records a STOP", dict(stopped_b2=True))):
        ad, pd, st = arms("f2final-" + re.sub(r"\W+", "-", label), **kw)
        quiet(mon3.final, ns(ad=ad, out=None))
        r3 = mon3.rjson(os.path.join(ad, "final.json"))["c3"]["result"]
        os.remove(os.path.join(ad, "final.json"))
        quiet(mon4.final, ns(ad=ad, pd=pd, seqstop=st, panelstop=os.path.join(TOP, "absent.PANEL.STOP"), out=None))
        r4 = mon4.rjson(os.path.join(ad, "final.json"))["c3"]
        case("F2", f"final C3: {label}", r3 == "PASS", f"R3 final: {r3}",
             r4["result"] == "INCONCLUSIVE", f"R4 final: {r4['result']} ({r4.get('why', '')[:110]})")
    ad, pd, st = arms("f2final-sane")
    quiet(mon4.final, ns(ad=ad, pd=pd, seqstop=st, panelstop=os.path.join(TOP, "absent.PANEL.STOP"), out=None))
    gcase("F2", "final C3 with four completed, unstopped arms and no latch still scores",
          mon4.rjson(os.path.join(ad, "final.json"))["c3"]["result"] == "PASS", "R4 final: PASS", "R3: PASS (same)")


# ======================================================================================================= finding 4
KM = ("Index Refs Address            Size       Wired      Name (Version) UUID <Linked Against>\n"
      "  158    0 0xfffffe0007e4c000 0x2c000    0x2c000    com.apple.driver.AppleParavirtGPUIOGPUFamily (1) {u1}<131 94 7 6 3 1>\n"
      "  159    0 0xfffffe0007e78000 0x8000     0x8000     com.apple.iokit.AppleParavirtIOSurface (1) {u2}<94 7 6 3 1>\n")


def f4():
    d = os.path.join(TOP, "f4")
    b = os.path.join(d, "drv.body")
    wr(b, KM.format(u1="", u2="7A448A27-1111-3222-8333-944455556603 "))
    r3, _ = quiet(mon3.drv, ns(body=b, out=os.path.join(d, "drv3.json"), pin=None))
    r4, j4 = quiet(mon4.drv, ns(body=b, out=os.path.join(d, "drv4.json"), pin=None))
    case("F4", "drv: a loaded-bundle line without its UUID", r3 == 0, f"R3 drv rc {r3} (uuid recorded as null)",
         r4 == 3, f"R4 drv rc {r4}: {(j4 or {}).get('why', '')[:120]}")
    gfx = open(os.path.join(D, "guest", "irqgfx")).read()
    mp = open(os.path.join(D, "guest", "irqmap")).read()
    for label, g, m_ in (("route <0x25 4> (edge) on both nubs: not the filed level route <0x25 1>", gfx, mp),
                         ("gfx and iosurface-mapper on different specifiers (not shared)",
                          gfx.replace("<2500000004000000>", "<2500000001000000>"),
                          mp.replace("<2500000004000000>", "<2600000001000000>"))):
        tag = re.sub(r"\W+", "-", label)[:20]
        wr(os.path.join(d, tag, "g"), g)
        wr(os.path.join(d, tag, "m"), m_)
        r3, _ = quiet(mon3.irqs, ns(gfx=os.path.join(d, tag, "g"), map=os.path.join(d, tag, "m"),
                                    out=os.path.join(d, tag, "i3.json"), pin=None))
        r4, j4 = quiet(mon4.irqs, ns(gfx=os.path.join(d, tag, "g"), map=os.path.join(d, tag, "m"),
                                     out=os.path.join(d, tag, "i4.json"), pin=None))
        case("F4", f"irqs: {label}", r3 == 0, f"R3 irqs rc {r3}", r4 == 3,
             f"R4 irqs rc {r4}: {(j4 or {}).get('why', '')[:120]}")
    g4 = os.path.join(D, "guest-r4")
    r4, j4 = quiet(mon4.irqs, ns(gfx=os.path.join(g4, "irqgfx"), map=os.path.join(g4, "irqmap"),
                                 out=os.path.join(d, "i4ok.json"), pin=None))
    gcase("F4", "irqs: both nubs share <0x25 1> behind one controller", r4 == 0 and j4["route_expected"] == [[37, 1]],
          f"R4 irqs rc {r4}, route {j4 and j4['gfx']['route']}", "R3: rc 0 without a route check (cases above)")
    q = subprocess.Popen(["sleep", "60"], start_new_session=True)
    KILL.append(q)
    wl = os.path.join(d, "watch.log")
    wr(wl, f"2026-12-11T10:00:00Z start vm=102 qemu_pid={q.pid} qdev_host_pid=4242 unit=u intid=38 (derived: x) "
           "plugin=? window=3.0s guest=off dry_run=0\n"
           "2026-12-11T10:00:01Z hb irqs=1 dropped=0 intx_fail_total=0 intx_fail_open=0 vgic=0001000 last_intx=None "
           "journal_lines=3 guest=off\n")
    r3, _ = quiet(mon3.ready, ns(watchlog=wl, qpid=q.pid, pid=4242, timeout=2.0, out=os.path.join(d, "r3.json")))
    r4, j4 = quiet(mon4.ready, ns(watchlog=wl, qpid=q.pid, pid=4242, timeout=2.0, intid=37,
                                  out=os.path.join(d, "r4.json")))
    case("F4", "watcher readiness with INTID 38 (not the filed route's host INTID 37)", r3 == 0, f"R3 ready rc {r3}",
         r4 == 3, f"R4 ready rc {r4}: {(j4 or {}).get('why', '')[:110]}")


# ======================================================================================================= finding 5
def f5():
    d = os.path.join(TOP, "f5")
    os.makedirs(d)
    pl = ("2026-12-11T10:58:00Z L117 icons stop handoff (exit): VM 102 hard-stop obligations: restart "
          "restart-20261211T105500Z-4242: stop record [submitted: qm stop 102 rc=0] => hard stop yes; PENDING BOOT CHECK: "
          "the first authorized VM 102 boot ... Accountable: the coordinator (86c833ac)\n")
    nl = "2026-12-11T11:20:00Z L117 icons exit handoff: no hard-stop obligation is pending from this window\n"
    for label, a, b, want in (("both handoffs carry the same PENDING obligation", pl, pl, ("ok", True)),
                              ("only one handoff carries it (disagree)", pl, "x\n", ("fail", None)),
                              ("a later 'no obligation' line discharges it in both", pl + nl, pl + nl, ("ok", False)),
                              ("PENDING without a restart ID", pl.replace("restart-20261211T105500Z-4242", "R"),
                               pl.replace("restart-20261211T105500Z-4242", "R"), ("fail", None))):
        t = re.sub(r"\W+", "-", label)[:24]
        wr(os.path.join(d, t, "ss1"), a)
        wr(os.path.join(d, t, "ss2"), b)
        rc, j = quiet(mon4.pending, ns(ss=[os.path.join(d, t, "ss1"), os.path.join(d, t, "ss2")],
                                       out=os.path.join(d, t, "p.json")))
        ok = (rc == 0 and j["pending"] is want[1]) if want[0] == "ok" else rc == 3
        gcase("F5", f"pending: {label}", ok, f"rc {rc}, pending {(j or {}).get('pending')} "
              f"{(j or {}).get('restart_ids', (j or {}).get('why', ''))}",
              "no `pending` mode; RED = run-doubles-r4.sh priorpend / pendagree on the R3 bytes")
    hn = int(time.time())
    gs = ("console=dima\nboot={b}\nbootuuid={u}\nnow={n}\ncu_Name=dima\ncu_kCGSSessionUserNameKey=dima\n"
          "cu_kCGSSessionOnConsoleKey=TRUE\ncu_kCGSessionLoginDoneKey=TRUE\ncu_sessions=1\nlw_root=1\nlw_user=1\n"
          "finder={f}\nwho_console=dima\n")
    U1, U2 = "11111111-0000-4000-8000-000000000001", "11111111-0000-4000-8000-000000000002"
    prev = os.path.join(d, "prev.json")
    wr(prev, json.dumps({"ok": True, "bootuuid": U1, "boot": hn - 600}))
    for label, txt, mode, extra, want in (
            ("boot: fresh boot after the previous arm's, Finder session", gs.format(b=hn - 100, u=U2, n=hn, f=1), "boot",
             dict(prevrec=prev), 0),
            ("boot: a stale boot (before the restart epoch)", gs.format(b=hn - 900, u=U2, n=hn, f=1), "boot",
             dict(prevrec=prev), 3),
            ("boot: the previous arm's boot again (after the restart epoch)", gs.format(b=hn - 600, u=U1, n=hn, f=1),
             "boot", dict(prevrec=prev, epoch0=hn - 700), 3),
            ("boot: no Finder session of the expected account", gs.format(b=hn - 100, u=U2, n=hn, f=0), "boot",
             dict(prevrec=prev), 3),
            ("boot: the guest clock 120 s off the host clock", gs.format(b=hn - 100, u=U2, n=hn + 120, f=1), "boot",
             dict(prevrec=prev), 3),
            ("pre: the running boot is not the arm's checked boot", gs.format(b=hn - 100, u=U2, n=hn, f=1), "pre",
             dict(checked=prev), 3),
            ("login window only (pre-read witness, no Finder needed)",
             "console=root\nboot={b}\nbootuuid={u}\nnow={n}\ncu_sessions=0\nlw_root=1\nlw_user=0\nfinder=0\nwho_console=\n"
             .format(b=hn - 100, u=U1, n=hn), "pre", dict(checked=prev), 0)):
        t = re.sub(r"\W+", "-", label)[:30]
        wr(os.path.join(d, t, "body"), txt)
        a = ns(body=os.path.join(d, t, "body"), gmode=mode, epoch0=hn - 300, hostnow=hn, guser="dima", prevrec=None,
               checked=None, out=os.path.join(d, t, "g.json"))
        a.__dict__.update(extra)
        rc, j = quiet(mon4.gstate, a)
        gcase("F5", f"gstate {label}", rc == want, f"rc {rc} (want {want}) {(j or {}).get('why', (j or {}).get('witness'))}",
              "no `gstate` mode; RED = run-doubles-r4.sh priorpend (no boot check linked) on the R3 bytes")
    H = "Timestamp               Ty Process[PID:TID]\n"
    ok1 = "2026-12-11 10:00:01.204331 Df kernel[0:1a2] (apfs) apfs_vfsop_mount:2077: disk3s1 mounting volume Macintosh HD\n"
    base = os.path.join(d, "base-classes.txt")
    wr(os.path.join(d, "base.body"), H + ok1)
    rc, _ = quiet(mon4.disklog, ns(body=os.path.join(d, "base.body"), err=None, since=1.0, gnow_epoch=2, baseline=None,
                                   classes_out=base, out=os.path.join(d, "base.json")))
    gcase("F5", "disklog: A1 baseline, one benign apfs line", rc == 0, f"rc {rc}", "no `disklog` mode")
    for label, txt, err, want in (
            ("a fault record (type F)", H + ok1.replace(" Df ", " F  "), "", 3),
            ("an i/o error line", H + ok1.replace("mounting volume", "I/O error on"), "", 3),
            ("a class the A1 boot lacks", H + ok1 + ok1.replace("apfs_vfsop_mount", "apfs_jhash_getvnode"), "", 3),
            ("the log read reported incompleteness on stderr", H + ok1, "log: unable to read all entries\n", 3),
            ("the same class set as A1", H + ok1, "", 0)):
        t = re.sub(r"\W+", "-", label)[:30]
        wr(os.path.join(d, t, "body"), txt)
        wr(os.path.join(d, t, "err"), err)
        rc, j = quiet(mon4.disklog, ns(body=os.path.join(d, t, "body"), err=os.path.join(d, t, "err"), since=1.0,
                                       gnow_epoch=2, baseline=base, classes_out=os.path.join(d, t, "c.txt"),
                                       out=os.path.join(d, t, "dl.json")))
        gcase("F5", f"disklog: {label}", rc == want, f"rc {rc} (want {want}) {(j or {}).get('why', '')[:100]}",
              "no `disklog` mode")
    for label, txt, want in (("GNOW first: the credited cutoff is recorded", "GNOW=1765450000\n" + H, 0),
                             ("no GNOW line: the cutoff is not recorded", H, 3)):
        t = re.sub(r"\W+", "-", label)[:30]
        wr(os.path.join(d, t, "body"), txt)
        rc, j = quiet(mon4.logcount, ns(body=os.path.join(d, t, "body"), gnow=True, pat="Host command timeout",
                                        icase=False, min=None, max=0, since=1765440000.0, out=os.path.join(d, t, "c4.json")))
        gcase("F5", f"logcount --gnow: {label}", rc == want and (want or j["cutoff_guest_epoch"] == 1765450000),
              f"rc {rc} cutoff {(j or {}).get('cutoff_guest_epoch')}", "no --gnow option (R3 c4-final has no cutoff)")


try:
    for f in (f1, f2, f4, f5):
        f()
finally:
    for p in KILL:
        try:
            p.kill()
            p.wait(5)
        except (OSError, subprocess.TimeoutExpired):
            pass
rg = [ok for k, ok in res if k == "RG"]
g = [ok for k, ok in res if k == "G"]
print(f"SUMMARY RG pass={sum(rg)}/{len(rg)} (RED on R3 and GREEN on R4)  G pass={sum(g)}/{len(g)} (R4-only modes)  "
      f"temp {TOP}")
sys.exit(0 if all(ok for _, ok in res) else 1)
