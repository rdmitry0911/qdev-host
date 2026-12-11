#!/usr/bin/python3 -I
"""r3-red-green.py - L126 R3: one RED-first case per defect of REWORK 092719Z findings 1-6.  Each case runs the R2 code
path as filed (r2/l126-mon.py 05f92d12 imported; r2/l126-seq.sh 80fbc41b functions sourced; r2/DRY-R2.txt d46008a0
step lines executed with /root/uvg/l126 -> a temp K) and expects the defect (RED), then runs the R3 code path on the
same input and expects the corrected outcome (GREEN).  Doubles from tests/doubles on PATH (systemctl, qm, journalctl,
the controller); no stand, guest, systemd, network or GPU.  Static cases (marked STATIC) check source text only where
R2 has no executable path for the requirement.  Usage: r3-red-green.py [R3DIR]   rc 0 = every case RED on R2, GREEN on R3."""
import hashlib
import importlib.util
import json
import os
import re
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
import types

sys.dont_write_bytecode = True
W =os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
R3 = sys.argv[1] if len(sys.argv) > 1 else W
R2 = os.path.join(W, "r2")
D = os.path.join(W, "tests", "doubles")
TOP = os.path.realpath(tempfile.mkdtemp(prefix="l126rg-"))
PATHD = os.path.join(TOP, "path")
ST = os.path.join(TOP, "st")
for d in (PATHD, ST, os.path.join(ST, "units"), os.path.join(ST, "guest")):
    os.makedirs(d)
for x in ("systemctl", "qm", "journalctl", "ssh", "ssh-keyscan", "ip", "ping", "dpkg-query", "systemd-run"):
    shutil.copy(os.path.join(D, x), PATHD)
    os.chmod(os.path.join(PATHD, x), 0o755)
os.environ.update(PATH=PATHD + ":" + os.environ["PATH"], DBL_ST=ST)
assert shutil.which("systemctl") == os.path.join(PATHD, "systemctl") and shutil.which("qm") == os.path.join(PATHD, "qm")
KILL, res = [], []


def load(path, name):
    s = importlib.util.spec_from_file_location(name, path)
    m = importlib.util.module_from_spec(s)
    s.loader.exec_module(m)
    return m


mon2 = load(os.path.join(R2, "l126-mon.py"), "mon2")
mon3 = load(os.path.join(R3, "l126-mon.py"), "mon3")


def case(fid, name, red, red_ev, green, green_ev):
    red, green = bool(red), bool(green)
    ok = red and green
    res.append(ok)
    print(f"{'PASS' if ok else 'FAIL'} {fid} {name}\n     R2 {'RED  ' if red else 'NOT RED'}: {red_ev}\n     R3 {'GREEN' if green else 'NOT GREEN'}: {green_ev}")


def sh(cmd, timeout=60, env=None):
    p = subprocess.run(["bash", "-c", cmd], capture_output=True, text=True, timeout=timeout, env=env)
    return p.returncode, (p.stdout + p.stderr).strip()


def holder(unit=None):
    p = subprocess.Popen(["sleep", "600"], start_new_session=True)
    KILL.append(p)
    if unit:
        with open(os.path.join(ST, "units", unit), "w") as f:
            f.write(f"{os.urandom(16).hex()} {p.pid}\n")
    return p


def wr(path, text, mode="w"):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, mode) as f:
        f.write(text)


def sha(path):
    return hashlib.sha256(open(path, "rb").read()).hexdigest()


def r2dry(n):
    with open(os.path.join(R2, "DRY-R2.txt")) as f:
        return f.read().splitlines()[n - 1]


class Server:
    """a control endpoint in its own process (so a test can bind its pid): stats from $ST/srv.* files"""
    CODE = r'''
import os, socket, sys, threading
st, path = sys.argv[1], sys.argv[2]
def rd(n, d):
    try: return open(os.path.join(st, n)).read().strip() or d
    except OSError: return d
s = socket.socket(socket.AF_UNIX); s.bind(path); s.listen(8)
n = [0]
def serve(c):
    with c:
        v = c.recv(100).decode().strip(); n[0] += 1
        if v == "stats":
            t = [f"seq={n[0]}", f"irqs={n[0]}", "irqs_dropped=0", f"intx_trigger_index={rd('srv.route','intx')}",
                 f"intx_line_gen={rd('srv.gen','1')}", f"intx_fail_total={rd('srv.fail','0')}", "intx_fail_open=0"]
            om = rd("srv.omit", "")
            c.sendall(("ok " + " ".join(x for x in t if not (om and x.startswith(om + "="))) + "\n").encode())
        else:
            c.sendall((f"ok {n[0]} 2880x1800 stride 11520 format 0x34325241\n" if rd("srv.display","on") == "on" else f"ok {n[0]} off\n").encode())
while True:
    c, _ = s.accept(); threading.Thread(target=serve, args=(c,), daemon=True).start()
'''

    def __init__(self, path):
        self.path = path
        self.p = subprocess.Popen([sys.executable, "-I", "-c", self.CODE, ST, path], start_new_session=True)
        KILL.append(self.p)
        for _ in range(50):
            if os.path.exists(path):
                break
            time.sleep(0.05)
        self.pid = self.p.pid
        self.pstart = mon3.proc_stat(self.pid)[1]


def setf(n, v):
    p = os.path.join(ST, n)
    if v is None:
        if os.path.exists(p):
            os.remove(p)
    else:
        wr(p, v)


def armdir(tag):
    d = os.path.join(TOP, tag)
    os.makedirs(os.path.join(d, "intx-watch"))
    wr(os.path.join(d, "intx-watch", "watch.log"), "x start\n")
    return d


def r3args(d, srv, q, **kw):
    a = types.SimpleNamespace(armdir=d, arm="B1", pid=srv.pid, pstart=srv.pstart, qpid=q.pid, seq="/bin/false",
                              watchunit="l126-iw-102-T", watchinv=None, serialunit=None, serialinv=None, ctl=srv.path,
                              panelstop=os.path.join(d, "PANEL.STOP"), seqstop=os.path.join(d, "L126.STOP"),
                              match_dir=None, poll_s=0.2, guest_every_s=0.2, no_guest=True,
                              watchdir=os.path.join(d, "intx-watch"), marker=os.path.join(d, "INTX-WATCH.marker"))
    a.__dict__.update(kw)
    return a


def r2args(d, srv, **kw):
    a = types.SimpleNamespace(armdir=d, phase="idle1", arm="B1", pid=srv.pid, pstart=srv.pstart, seq="/bin/false",
                              since=time.time(), seconds=1.5, match=None, marker=os.path.join(d, "INTX-WATCH.marker"),
                              watchdir=os.path.join(d, "intx-watch"))
    a.__dict__.update(kw)
    return a


def r2_run(a, extra=None):
    mon2.CTL = a._ctl
    mon2.LATCH = os.path.join(a.armdir, "PANEL.STOP")
    mon2.POLL_S = 0.2
    mon2.GUEST_EVERY_S = 1e9
    if extra:
        extra()
    ph = mon2.Phase(a)
    t0 = time.time()
    rc = ph.run()
    return rc, ph.stop_why, time.time() - t0


# ======================================================================================================= finding 1
def f1():
    K = os.path.join(TOP, "f1K")
    for d in ("bin", "phase", "arms", "lane"):
        os.makedirs(os.path.join(K, d))
    shutil.copy(os.path.join(D, "ctl-double.sh"), os.path.join(K, "bin", "l125-stand.sh"))
    shutil.copy(os.path.join(D, "inv-double.py"), os.path.join(K, "bin", "l125-procinv.py"))
    os.chmod(os.path.join(K, "bin", "l125-stand.sh"), 0o755)
    env = dict(os.environ, DBL_LANED=os.path.join(K, "lane"), DBL_OWNERF=os.path.join(K, "owner"), DBL_C102="/nonexistent",
               DBL_DD=K, DBL_SEATCONF=os.path.join(K, "seat.conf"))
    wr(os.path.join(K, "owner"), "104\n")
    cs, isha = sha(os.path.join(K, "bin", "l125-stand.sh")), sha(os.path.join(K, "bin", "l125-procinv.py"))
    # R2: its function block (everything before `case $PH in`), K pointed at the temp K; triage at S0 (no claim, no units)
    shutil.copy(os.path.join(R2, "l126-mon.py"), os.path.join(K, "bin", "l126-mon.py"))
    wr(os.path.join(K, "params"), f"CTL_SHA={cs}\nINV_SHA={isha}\n")
    src = open(os.path.join(R2, "l126-seq.sh")).read().split("\ncase $PH in")[0].replace("K=/root/uvg/l126;", f"K={K};", 1)
    wr(os.path.join(TOP, "r2defs.sh"), src)
    h = holder("intx-watch-102")
    rc, out = sh(f"source {TOP}/r2defs.sh; PH=s0; triage 'S0 conflict test'", env=env)
    r2_stopped = h.poll() is not None
    r2_latched = os.path.exists(os.path.join(K, "PANEL.STOP"))
    # R3: its function block with a test constants block; the same S0 conflict
    K3 = os.path.join(TOP, "f1K3")
    shutil.copytree(K, K3, ignore=shutil.ignore_patterns("PANEL.STOP", "L126.STOP", "*.log", "l126-mon.py", "params"))
    shutil.copy(os.path.join(R3, "l126-mon.py"), os.path.join(K3, "bin", "l126-mon.py"))
    consts = (f"K={K3}\nCTL_SHA={cs}\nINV_SHA={isha}\nMON_SHA={sha(os.path.join(K3, 'bin', 'l126-mon.py'))}\n"
              f"LANED={K3}/lane; UST={K3}/ust; FLOCKF={K3}/flock\nDD={K3}/dd; DD104={K3}/dd104\nOWNERF={K3}/owner\n"
              f"C102=/nonexistent; QSERIAL=/nonexistent\nWINDOW_S=9600; ARM_NEED_S=10; EXIT_RESERVE_S=10; RESTART_MIN_S=5; EXIT_RESTART_S=700\n")
    s3 = open(os.path.join(R3, "l126-seq.sh")).read()
    s3 = re.sub(r"(?s)(# ==== host constants[^\n]*\n).*?(# ==== end host constants)", lambda m: m.group(1) + consts + m.group(2), s3)
    wr(os.path.join(TOP, "r3defs.sh"), s3.split("\ncase $PH in")[0])
    h3 = holder("intx-watch-102")
    rc3, out3 = sh(f"source {TOP}/r3defs.sh; PH=s0; triage 'S0 conflict test'", env=env)
    tl = open(os.path.join(K3, "seq.log")).read()
    ro = "triage ctl stop-show rc=0" in tl and "triage ctl inventory rc=0" in tl and "state 104 not run" in tl
    case("F1", "S0 conflict: triage stops a watcher it does not own and latches PANEL.STOP via state 104 without a pin",
         r2_stopped and r2_latched, f"foreign intx-watch-102 stopped={r2_stopped}, PANEL.STOP={r2_latched}",
         rc3 == 4 and h3.poll() is None and not os.path.exists(os.path.join(K3, "PANEL.STOP")) and ro,
         f"rc {rc3}, foreign watcher running={h3.poll() is None}, PANEL.STOP={os.path.exists(os.path.join(K3, 'PANEL.STOP'))}, "
         f"read-only stop-show+inventory rc 0, state 104 not run={ro}")
    # in-flight cap: R2 step has none (an outer timeout has to kill it); R3 step 2 c cuts and triages
    rc_r2, _ = sh(f"timeout 6 bash -c 'source {TOP}/r2defs.sh; PH=arm; step \"sleep 30\"'", env=env)
    t0 = time.time()
    rc3, out3 = sh(f"source {TOP}/r3defs.sh; PH=arm; step 2 c 'sleep 30'", env=env)
    t3 = time.time() - t0
    case("F1", "in-flight step bound: R2 runs a step until something outside kills it",
         rc_r2 == 124, f"outer timeout fired (rc {rc_r2}); R2 step has no cap",
         rc3 == 4 and t3 < 8 and "step cap 2s" in out3, f"rc {rc3} in {t3:.1f} s: {out3.splitlines()[-1][:110] if out3 else ''}")
    # exit after a STOP in a partial s1: R2 refuses any phase while L126.STOP exists and requires s1.done
    r2src = open(os.path.join(R2, "l126-seq.sh")).read()
    ex2 = r2src.split("\nexit)", 1)[1].split("\n*)", 1)[0]
    s3x = s3.split("\nexit)", 1)[1].split("\n*)", 1)[0]
    case("F1", "exit after a partial s1/cutover or a STOP (STATIC: R2 entry refuses on L126.STOP; s1.done required; restart always)",
         "[ -e $PD/s1.done ]" in ex2 and 'step "$C restart stopped"' in ex2 and "if [ -e \"$ISTOP\" ] || [ -e \"$PSTOP\" ]" in r2src,
         "R2 exit: s1.done precondition, unconditional `restart stopped`, entry refuses with L126.STOP",
         "claim.done" in s3x and "compgen -G \"$PD/arm-*.slot\"" in s3x and "entry exit" in s3x,
         "R3 exit: claim.done, restart only with an arm slot (else the stopped terminal is checked), entry exit admits L126.STOP (harness: partial, ownstop)")
    case("F1", "restart budget (STATIC: R2 passes no RESTART_S; the controller default is 900 s)",
         "RESTART_S" not in r2src, "no RESTART_S in R2",
         'RESTART_S=$RS $C restart $QX' in s3 and 'RESTART_S=$RS $C restart stopped' in s3,
         "R3 passes RESTART_S from the budget (harness green: 900/900/700)")


# ======================================================================================================= finding 2
def f2():
    q = holder()
    # readiness: R2 accepts any INTID line after its PID loop; R3 refuses a start record of another boot
    d = armdir("f2ready")
    wr(os.path.join(d, "arm.pin"), "4242 1 1\n")
    wr(os.path.join(d, "intx-watch", "watch.log"),
       "2026-12-11T10:00:00Z start vm=102 qemu_pid=1 qdev_host_pid=9999 unit=u intid=37 (derived) plugin=? window=3.0s\n"
       "2026-12-11T10:01:00Z hb irqs=1 dropped=0 intx_fail_total=0 intx_fail_open=0 vgic=0001000 last_intx=None journal_lines=3 guest=off\n")
    line = r2dry(70).replace("/root/uvg/l126/arms/A1", d).replace("seq 120", "seq 1")
    rc2, _ = sh(line)
    a = types.SimpleNamespace(watchlog=os.path.join(d, "intx-watch", "watch.log"), qpid=q.pid, pid=4242, timeout=2.0,
                              out=os.path.join(d, "ready.json"))
    rc3 = mon3.ready(a)
    case("F2", "readiness bound to this boot: a start record of another qdev-host PID",
         rc2 == 0, f"R2 readiness step rc {rc2} (the trailing grep took any INTID)",
         rc3 == 3, f"ready rc {rc3}: {json.load(open(a.out)).get('why', '')[:100]}")
    # missing intx_fail_total, journal EOF, trigger.txt without marker: R2 Phase vs R3 ArmMon
    srv = Server(os.path.join(TOP, "f2.sock"))
    holder("intx-watch-102")
    holder("l126-iw-102-T")
    inv = open(os.path.join(ST, "units", "l126-iw-102-T")).read().split()[0]
    for n, setup, clean, want in (
            ("missing intx_fail_total", lambda: setf("srv.omit", "intx_fail_total"), lambda: setf("srv.omit", None), "stats lacks"),
            ("trigger.txt before the marker", None, None, "trigger.txt")):
        d = armdir("f2-" + n.split()[0])
        if setup:
            setup()
        if n.startswith("trigger"):
            wr(os.path.join(d, "intx-watch", "trigger.txt"), "2026-12-11T10:00:00Z T2-vgic-level-stuck\n")
        a2 = r2args(d, srv)
        a2._ctl = srv.path
        rc2, why2, _ = r2_run(a2)
        m = mon3.ArmMon(r3args(d, srv, q, watchinv=inv))
        m.jproc = subprocess.Popen(["sleep", "30"])
        KILL.append(m.jproc)
        m.poll_once(1)
        if clean:
            clean()
        case("F2", f"host STOP on {n}", why2 is None, f"R2 phase rc {rc2}, stop={why2}",
             m.stop_why is not None and want in m.stop_why, f"STOP: {m.stop_why}")
    d = armdir("f2-eof")
    setf("journal.eof", "1")
    a2 = r2args(d, srv)
    a2._ctl = srv.path
    rc2, why2, _ = r2_run(a2)
    m = mon3.ArmMon(r3args(d, srv, q, watchinv=inv))
    m.journal()
    setf("journal.eof", None)
    case("F2", "journal follower EOF", why2 is None, f"R2 phase rc {rc2}, stop={why2}",
         m.stop_why is not None and "journal follower ended" in m.stop_why and m.jlost, f"STOP: {m.stop_why}")
    # a blocking guest probe must not delay the host STOP
    stub = os.path.join(TOP, "slowseq.sh")
    wr(stub, "#!/bin/bash\nsleep 20\nexit 1\n")
    os.chmod(stub, 0o755)
    d = armdir("f2-block")
    a2 = r2args(d, srv, seq=stub, seconds=40)
    a2._ctl = srv.path

    def flip():
        time.sleep(1.0)
        setf("srv.fail", "1")
    threading.Thread(target=flip, daemon=True).start()
    mon2.GUEST_EVERY_S = 0
    mon2.CTL, mon2.LATCH, mon2.POLL_S = srv.path, os.path.join(d, "PANEL.STOP"), 0.2
    ph = mon2.Phase(a2)
    t0 = time.time()
    ph.run()
    t2 = time.time() - t0
    setf("srv.fail", None)
    d = armdir("f2-block3")
    wr(os.path.join(d, "guest-boot-epoch"), "1765400000\n")
    a3 = r3args(d, srv, q, watchinv=inv, seq=stub, no_guest=False)
    m = mon3.ArmMon(a3)
    th = threading.Thread(target=m.run, daemon=True)
    t0 = time.time()
    th.start()
    time.sleep(1.0)
    t1 = time.time()
    setf("srv.fail", "1")
    th.join(30)
    t3 = time.time() - t1
    setf("srv.fail", None)
    case("F2", "a blocking guest probe does not delay the host STOP",
         t2 > 15, f"R2 stopped {t2:.1f} s after start (fail_total=1 at 1 s; the inline probe blocked)",
         m.stop_why is not None and "intx_fail_total=1" in m.stop_why and t3 < 3,
         f"R3 STOP {t3:.1f} s after fail_total=1 while the probe thread was blocked: {m.stop_why}")
    # the burst's own terminal: R2's step status is the monitor's (wait $M1); a failed Finder run is masked
    rc2, _ = sh("sleep 0.2 & M1=$!; sleep 0.1; false > /dev/null; wait $M1")
    s3 = open(os.path.join(R3, "l126-seq.sh")).read()
    case("F2", "the workload's successful terminal (R2 construct `& M1; ...; gx burst > f; wait $M1`, executed)",
         rc2 == 0, f"rc {rc2} with a failed workload command",
         "BURST_DONE\\ n=[1-9][0-9]*" in s3 and 'step $(( BURST_S + 40 )) c "$SELF gx burst $c"' in s3,
         "R3: the burst is its own cancellable step and requires rc 0 and BURST_DONE n>=1 (harness: burstfail)")
    r2src = open(os.path.join(R2, "l126-seq.sh")).read()
    case("F2", "the bound PID's journal from the restart (STATIC: R2 `ourlog` reads the unit from arm.pin time)",
         'ourlog \\"\\$(date -u -d @\\$(cut -d\' \' -f3 $A/arm.pin)' in r2src, "R2 end-of-arm ourlog by unit since arm.pin",
         '"_PID=$p" --since "@$s"' in s3 and "jcollect \"$A\" stop" in s3,
         "R3 jcollect: _SYSTEMD_UNIT + _PID since the restart slot, arm header, also at STOP (harness: ownstop)")


# ======================================================================================================= finding 3
def f3():
    S = [(1.0, 0, 0, 0, 0, 0, None, 0, "1"), (5.0, 900, 765, 0, 0, 0, None, 9, "1")]
    w2 = mon2.Phase.window(types.SimpleNamespace(samples=S))
    P = [(0.5, True, "1", "intx", "0", 1), (6.0, True, "2", "intx", "0", 2)]
    w3 = mon3.window(S, P, 0, 10)
    case("F3", "a generation change seen only by a poll", w2[0] is not None, f"R2 window valid (scored, reason {w2[1]})",
         w3[0] is None and "generation" in w3[1], f"R3: {w3[1]}")
    P = [(0.5, True, "1", "intx", "0", 1), (3.0, False, None, None, None, None), (6.0, True, "1", "intx", "0", 2)]
    w3 = mon3.window(S, P, 0, 10)
    case("F3", "an unknown generation (failed poll) inside the window", w2[0] is not None, "R2 has no poll record: valid",
         w3[0] is None and "failed" in w3[1], f"R3: {w3[1]}")
    w3 = mon3.window(S, [(6.0, True, "1", "intx", "0", 2)], 0, 10)
    case("F3", "no boundary poll before the first sample", w2[0] is not None, "R2 valid",
         w3[0] is None and "before the first sample" in w3[1], f"R3: {w3[1]}")
    w3 = mon3.window(S, [(0.5, True, "1", "intx", "0", 1), (6.0, True, "1", "intx", "0", 2)], 0, 10, jlost=[3.0])
    case("F3", "journal loss inside the window", w2[0] is not None, "R2 valid",
         w3[0] is None and "journal" in w3[1], f"R3: {w3[1]}")
    w3 = mon3.window(S, [(0.5, True, "1", "intx", "0", 1), (6.0, True, "1", "intx", "0", 2)], 0, 10, live=True, now_t=30)
    case("F3", "live decisions suppressed on stale stats (STATIC on the R2 side)", True, "R2 live_rate uses samples only (no staleness notion)",
         w3[0] is None and "stale" in w3[1], f"R3: {w3[1]}")
    # B2 matching: a scored A2 with rate 0 hides a valid A1
    d = os.path.join(TOP, "f3m")
    for arm, rate in (("A2", 0.0), ("A1", 0.8)):
        wr(os.path.join(d, arm, "idle1.json"), json.dumps({"scored": True, "rate": rate}))
        wr(os.path.join(d, arm, "mon-idle1.json"), json.dumps({"valid": True, "rate": rate}))
    ph = types.SimpleNamespace(a=types.SimpleNamespace(arm="B2"), samples=[(0, 0, 0, 0, 0, 0, 0, 0, "1"), (1, 600, 840, 0, 0, 0, 0, 0, "1")],
                               stop_why=None, match=[(os.path.join(d, "A2", "idle1.json"), 0.0), (os.path.join(d, "A1", "idle1.json"), 0.8)])
    ph.window = lambda: mon2.Phase.window(ph)
    ph.stop = lambda why: setattr(ph, "stop_why", why)
    mon2.Phase.live_rate(ph)
    m3 = mon3.select_match("idle1", [os.path.join(d, "A2"), os.path.join(d, "A1")])
    case("F3", "B2 relative match: the first usable positive rate (A2 rate 0, A1 0.8; B2 1.4)",
         ph.stop_why is None, "R2: A2 selected, zero-rate guard skipped the rule; no relative STOP",
         m3["arm"] == "A1" and 1.4 > mon3.REL_RATE * m3["rate"], f"R3 selects {m3['arm']} rate {m3['rate']}: 1.4 > 1.2 stops")
    # C3: pooled per arm (R2) vs the intersection of valid phases in all four arms (R3 final)
    ad = os.path.join(TOP, "f3c3")
    for arm in ("A1", "B1", "A2", "B2"):
        ph = {"idle1": {"valid": True, "dN": 1000, "dcpu_ticks": 100}, "idle2": {"valid": True, "dN": 1000, "dcpu_ticks": 100},
              "sleep1": {"valid": True, "dN": 1000, "dcpu_ticks": 100}}
        if arm == "B1":
            ph["burst1"] = {"valid": True, "dN": 1000, "dcpu_ticks": 900}      # valid only in B1
        wr(os.path.join(ad, arm, "score.json"), json.dumps({"stop": {"stopped": False}, "phases": ph}))
        for n, r in ph.items():
            wr(os.path.join(ad, arm, f"mon-{n}.json"), json.dumps(dict(r, phase=n, scored=True, dA=0, dR=0, dM=None)))
    mon2.score(types.SimpleNamespace(armdir=os.path.join(ad, "B1")))
    pooled = json.load(open(os.path.join(ad, "B1", "score.json")))["pooled_scored"]
    r2b1 = pooled["dcpu_ticks"] / pooled["dN"]
    for arm in ("A1", "B1", "A2", "B2"):
        ph = {n: {"valid": True, "dN": 1000, "dcpu_ticks": 100} for n in ("idle1", "idle2", "sleep1")}
        if arm == "B1":
            ph["burst1"] = {"valid": True, "dN": 1000, "dcpu_ticks": 900}
        wr(os.path.join(ad, arm, "score.json"), json.dumps({"stop": {"stopped": False}, "phases": ph}))
    mon3.final(types.SimpleNamespace(ad=ad))
    c3 = json.load(open(os.path.join(ad, "final.json")))["c3"]
    case("F3", "C3 on the phases valid in all four arms", abs(r2b1 - 0.3) < 1e-9,
         f"R2 pooled B1 {r2b1:.2f} ticks/raise vs A 0.10 (includes a phase no other arm has)",
         c3["result"] == "PASS" and c3["common_phases"] == ["idle1", "idle2", "sleep1"],
         f"R3 final {c3['result']} over {c3['common_phases']}")
    # VM 103 guard with a failing unit query
    setf("systemctl.fail", "1")
    rc2, _ = sh(r2dry(63))
    rc3, _ = sh(SEQ3_DRY_VM103)
    setf("systemctl.fail", None)
    case("F3", "VM 103 positively stopped (the unit query fails)", rc2 == 0, f"R2 per-arm guard rc {rc2} (`!= active` on an error)",
         rc3 != 0, f"R3 per-arm guard rc {rc3}")
    case("F3", "burst exposure and STOP status in the acceptance record (STATIC)", "burst_exposure" not in open(os.path.join(R2, "l126-mon.py")).read(),
         "R2 score.json: phases + pooled only", "burst_exposure" in open(os.path.join(R3, "l126-mon.py")).read() and '"stop": {"monitor"' in open(os.path.join(R3, "l126-mon.py")).read(),
         "R3 score.json: stop (monitor, sequence latch), c2a_abs/rel, burst_exposure, C1, tuple, guest, C4, wakes (harness green)")


# ======================================================================================================= finding 4
def f4():
    K = os.path.join(TOP, "f4")
    os.makedirs(K)
    ok_f, ok2 = os.path.join(K, "fw.fd"), os.path.join(K, "zz.dtb")     # sorted: the missing file first, a good one last
    wr(ok_f, "fw")
    wr(ok2, "dtb")
    wr(os.path.join(K, "s0-showcmd.txt"), f"/usr/bin/kvm -bios {os.path.join(K, 'aa-missing.fd')} -dtb {ok2}\n")
    line = r2dry(16).replace("/root/uvg/l126", K)
    rc2, _ = sh(line)
    # R3: the same command line, through tuple-pin (qm double)
    qbin = shutil.which("true")
    wr(os.path.join(ST, "102.conf"), "serial0: socket\nnet0: virtio=BC:24:11:A1:6B:02,bridge=vmbr1\n")
    wr(os.path.join(ST, "showcmd.txt"), f"{K}/qemu-system-aarch64 -bios {K}/aa-missing.fd -dtb {ok2} -drive file={K}/d.raw,if=none,format=raw\n")
    shutil.copy(qbin, os.path.join(K, "qemu-system-aarch64"))
    wr(os.path.join(K, "d.raw"), "\0" * 4096)
    rc3 = mon3.tuple_pin(types.SimpleNamespace(vmid="102", out=os.path.join(K, "pin-a.json")))
    case("F4", "a failed per-file hash sticks", rc2 == 0, f"R2 S0 hash loop rc {rc2} with a missing firmware file",
         rc3 == 3 and not os.path.exists(os.path.join(K, "pin-a.json")), f"R3 tuple-pin rc {rc3}, no pin written")
    wr(os.path.join(K, "s0-showcmd.txt"), f"/usr/bin/kvm -bios {ok_f}\n")
    rc2, _ = sh(r2dry(17).replace("/root/uvg/l126", K))
    empty = os.path.getsize(os.path.join(K, "s0-disk-chain.json")) == 0
    wr(os.path.join(ST, "showcmd.txt"), f"{K}/qemu-system-aarch64 -bios {ok_f}\n")
    rc3 = mon3.tuple_pin(types.SimpleNamespace(vmid="102", out=os.path.join(K, "pin-b.json")))
    case("F4", "a missing disk match fails", rc2 == 0 and empty, f"R2 chain step rc {rc2}, empty chain file={empty}",
         rc3 == 3, f"R3 tuple-pin rc {rc3}")
    # the configured OS disk (qm config virtio0) absent from the command line, another disk present
    wr(os.path.join(ST, "102.conf"), "serial0: socket\nnet0: virtio=BC:24:11:A1:6B:02,bridge=vmbr1\nvirtio0: local-zfs:vm-102-disk-1,size=1G\n")
    wr(os.path.join(K, "s0-showcmd.txt"), f"/usr/bin/kvm -bios {ok_f} -drive file={K}/d.raw,if=none,format=raw\n")
    rc2, _ = sh(r2dry(17).replace("/root/uvg/l126", K))
    wr(os.path.join(ST, "showcmd.txt"), f"{K}/qemu-system-aarch64 -bios {ok_f} -drive file={K}/d.raw,if=none,format=raw\n")
    out = subprocess.run([sys.executable, "-I", os.path.join(R3, "l126-mon.py"), "tuple-pin", "--vmid", "102", "--out",
                          os.path.join(K, "pin-v.json")], capture_output=True, text=True, timeout=60)
    case("F4", "the configured disk (virtio0) must be the command line's drive-virtio0 volume", rc2 == 0,
         f"R2 chain step rc {rc2} (any .raw/.qcow2 file matches)",
         out.returncode == 3 and "configured disk virtio0" in out.stdout, f"R3 tuple-pin rc {out.returncode}: "
         + next((x for x in out.stdout.splitlines() if "virtio0" in x), "")[:110])
    wr(os.path.join(ST, "102.conf"), "serial0: socket\nnet0: virtio=BC:24:11:A1:6B:02,bridge=vmbr1\n")
    # live comparison: R3 tuple-check against a running process with another argv (R2 has none: STATIC)
    wr(os.path.join(ST, "showcmd.txt"), f"{K}/qemu-system-aarch64 -bios {ok_f} -drive file={K}/d.raw,if=none,format=raw\n")
    rcp = mon3.tuple_pin(types.SimpleNamespace(vmid="102", out=os.path.join(K, "pin-c.json")))
    shutil.copy(shutil.which("sleep"), os.path.join(K, "qemu-system-aarch64"))
    pin = json.load(open(os.path.join(K, "pin-c.json")))
    pin["qemu_sha256"] = sha(os.path.join(K, "qemu-system-aarch64"))
    wr(os.path.join(K, "pin-c.json"), json.dumps(pin))
    p = subprocess.Popen([os.path.join(K, "qemu-system-aarch64"), "600"])
    KILL.append(p)
    time.sleep(0.3)
    rc3 = mon3.tuple_check(types.SimpleNamespace(pin=os.path.join(K, "pin-c.json"), qpid=p.pid, out=os.path.join(K, "chk.json")))
    why = json.load(open(os.path.join(K, "chk.json")))["errors"]
    r2src = open(os.path.join(R2, "l126-seq.sh")).read()
    case("F4", "the bound boot compared with the S0 pin before workload (R2: no comparison, STATIC)",
         "tuple-check" not in r2src and "/proc/$QPID" not in r2src, "R2 never reads the running QEMU",
         rcp == 0 and rc3 == 3 and any("argv differs" in e for e in why), f"R3 tuple-check rc {rc3}: {why[0][:100]}")
    # guest id with an empty configured MAC (qm config without net0)
    gk = os.path.join(TOP, "f4g")
    for d in ("bin", "arms/A1"):
        os.makedirs(os.path.join(gk, d))
    wr(os.path.join(gk, "bin", "l126-seq.sh"), "#!/bin/bash\nprintf '25C56\\nBB0F-UUID\\n{ sec = 1765400000, usec = 0 }\\nbc:24:11:a1:6b:02\\n'\n")
    os.chmod(os.path.join(gk, "bin", "l126-seq.sh"), 0o755)
    wr(os.path.join(PATHD, "ssh-keyscan"), "#!/bin/bash\necho \"10.99.0.131 $(cat " + ST + "/hostkey.line)\"\n")
    subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-C", "", "-f", os.path.join(TOP, "hk")], check=True)
    wr(os.path.join(ST, "hostkey.line"), " ".join(open(os.path.join(TOP, "hk.pub")).read().split()[:2]) + "\n")
    fp = subprocess.run(["ssh-keygen", "-l", "-f", os.path.join(TOP, "hk.pub")], capture_output=True, text=True).stdout.split()[1]
    wr(os.path.join(ST, "102.conf"), "serial0: socket\n")
    line = r2dry(72).replace("/root/uvg/l126", gk).replace("<GUEST_BUILD>", "25C56").replace("<GUEST_FP>", fp)
    rc2, _ = sh(line)
    wr(os.path.join(TOP, "id.body"), "BUILD=25C56\nBOOTUUID=0F5A1B8E-1111-3222-8333-944455556601\nBOOTTIME={ sec = 1765400000, usec = 1 } x\n\tether bc:24:11:a1:6b:02\n")
    rc3 = mon3.gid(types.SimpleNamespace(body=os.path.join(TOP, "id.body"), build="25C56", mac="", prev=None,
                                         out=os.path.join(TOP, "id.json"), epoch_out=os.path.join(TOP, "id.epoch")))
    case("F4", "the configured MAC must be non-empty and live", rc2 == 0, f"R2 id step rc {rc2} with no net0 in qm config (grep '')",
         rc3 == 3, f"R3 gid rc {rc3}: {json.load(open(os.path.join(TOP, 'id.json')))['why']}")
    wr(os.path.join(TOP, "id2.json"), json.dumps({"boot_uuid": "0F5A1B8E-1111-3222-8333-944455556601"}))
    rc3 = mon3.gid(types.SimpleNamespace(body=os.path.join(TOP, "id.body"), build="25C56", mac="bc:24:11:a1:6b:02",
                                         prev=[os.path.join(TOP, "id2.json")], out=os.path.join(TOP, "id3.json"),
                                         epoch_out=os.path.join(TOP, "id3.epoch")))
    case("F4", "a fresh boot per arm (boot session UUID; R2: none, STATIC)", "bootsessionuuid" in r2src and "BOOTUUID" not in r2src,
         "R2 prints the UUID, never compares it", rc3 == 3, f"R3 gid rc {rc3} on a repeated boot UUID")
    # the controller's g echo: "paravirt" in the echo passes R2; the F5 nodes lack device-id eeee: R2 fails real output
    echo = ("2026-12-11T10:00:00.000Z g: g rc=0: /usr/bin/kmutil showloaded --list-only 2>/dev/null | /usr/bin/grep -i -E "
            "\"paravirt|virgl|uniq\"; echo BRIDGE_LOADED=$(...)\n")
    wr(os.path.join(TOP, "drv-echo.txt"), "BRIDGE_LOADED=0\n" + echo)
    e2, _ = sh(f"grep -q 'BRIDGE_LOADED=0' {TOP}/drv-echo.txt && grep -q -i 'paravirt' {TOP}/drv-echo.txt")
    real = open(os.path.join(D, "guest", "drv")).read() + open(os.path.join(D, "guest", "irqgfx")).read()
    wr(os.path.join(TOP, "drv-real.txt"), "BRIDGE_LOADED=0\n" + real + echo)
    f2_, _ = sh(f"grep -q -i -E '\"device-id\" = <eeee' {TOP}/drv-real.txt")
    wr(os.path.join(TOP, "drv-echo.body"), "No variant specified, falling back to release\n")
    rc3a = mon3.drv(types.SimpleNamespace(body=os.path.join(TOP, "drv-echo.body"), pin=None, out=os.path.join(TOP, "d1.json")))
    rc3b = mon3.drv(types.SimpleNamespace(body=os.path.join(D, "guest", "drv"), pin=None, out=os.path.join(TOP, "d2.json")))
    case("F4", "stock driver from the loaded-kext records, not the command echo; F5 nodes have no device-id eeee",
         e2 == 0 and f2_ != 0, f"R2: echo-only capture passes paravirt+bridge greps (rc {e2}); F5-shaped output fails device-id (rc {f2_})",
         rc3a == 3 and rc3b == 0, f"R3 drv: echo-only body rc {rc3a}, two stock bundle entries rc {rc3b}")
    t1 = open(os.path.join(D, "guest", "tools")).read()
    wr(os.path.join(TOP, "tools-A1.txt"), t1 + "2026-12-11T10:00:00.000Z g: g rc=0: /usr/bin/shasum -a 256 ...\n")
    wr(os.path.join(TOP, "tools-B1.txt"), t1 + "2026-12-11T10:31:07.412Z g: g rc=0: /usr/bin/shasum -a 256 ...\n")
    rc2, _ = sh(f"cmp -s {TOP}/tools-A1.txt {TOP}/tools-B1.txt")
    wr(os.path.join(TOP, "tools.body"), t1)
    pin = os.path.join(TOP, "tools.pin")
    r3a = mon3.tools(types.SimpleNamespace(body=os.path.join(TOP, "tools.body"), pin=pin, out=os.path.join(TOP, "t1.json")))
    r3b = mon3.tools(types.SimpleNamespace(body=os.path.join(TOP, "tools.body"), pin=pin, out=os.path.join(TOP, "t2.json")))
    wr(os.path.join(TOP, "tools2.body"), t1.replace("1111111111111111111111111111111111111111111111111111111111111101", "2" * 64))
    r3c = mon3.tools(types.SimpleNamespace(body=os.path.join(TOP, "tools2.body"), pin=pin, out=os.path.join(TOP, "t3.json")))
    case("F4", "identical guest tools at B1 do not stop it", rc2 == 1, f"R2 raw cmp rc {rc2} (the echo line differs): B1 STOP",
         r3a == 0 and r3b == 0 and r3c == 3, f"R3 digests: A1 {r3a}, B1 identical {r3b}, a changed digest {r3c}")
    ctl = subprocess.run(["git", "-C", "/srv/project/apple-virgl", "show",
                          "36e3bb49fa:evidence/runs/l125-hdmi-display1-stand/l125-stand.sh"], capture_output=True, text=True).stdout
    s3 = open(os.path.join(R3, "l126-seq.sh")).read()
    case("F4", "guest sessions authenticated by the S0-pinned key (STATIC + harness)",
         "StrictHostKeyChecking=no" in ctl and '"$CTLP" g "$T"' in r2src, "R2 guest access = controller g (StrictHostKeyChecking=no)",
         "-o StrictHostKeyChecking=yes" in s3 and '-o UserKnownHostsFile="$KH"' in s3 and " g " not in s3.split("CTL_OPS=")[1].split("\n")[0],
         "R3 gssh: StrictHostKeyChecking=yes against the S0 window known_hosts; `g` not admitted (harness: hostkey, all sessions strict=1)")


# ======================================================================================================= finding 5
def f5():
    srv = Server(os.path.join(TOP, "f5.sock"))
    q = holder()
    stub = os.path.join(TOP, "failseq.sh")
    cnt = os.path.join(TOP, "probes.n")
    wr(stub, f"#!/bin/bash\necho x >> {cnt}\nexit 1\n")
    os.chmod(stub, 0o755)
    holder("intx-watch-102")
    stops = []
    for ph in ("idle1", "sleep1"):
        d = armdir("f5-" + ph)
        wr(os.path.join(d, "intx-watch", "watch.log"), "x\n")
        a2 = r2args(d, srv, seq=stub, seconds=0.3, phase=ph)      # at most two poll iterations, a probe in each
        a2._ctl = srv.path
        mon2.CTL, mon2.LATCH, mon2.POLL_S, mon2.GUEST_EVERY_S = srv.path, os.path.join(d, "PANEL.STOP"), 0.2, 0
        p = mon2.Phase(a2)
        p.run()
        stops.append(p.stop_why)
    n2 = len(open(cnt).read().split())
    d = armdir("f5-r3")
    wr(os.path.join(d, "guest-boot-epoch"), "1765400000\n")
    holder("l126-iw-102-T")
    inv = open(os.path.join(ST, "units", "l126-iw-102-T")).read().split()[0]
    m = mon3.ArmMon(r3args(d, srv, q, seq=stub, watchinv=inv, guest_every_s=0.2))
    th = threading.Thread(target=m.guest, daemon=True)
    th.start()
    th.join(10)
    case("F5", "guest probe failures count across phases (one count per boot)",
         n2 >= 3 and stops == [None, None], f"R2: {n2} consecutive failed probes over two phases, no STOP (gfail reset per phase)",
         m.stop_why is not None and "3 consecutive" in m.stop_why, f"R3: {m.stop_why}")
    # the producer status: R2's probe pipeline ends in awk; R3's guest command's own rc reaches the END marker
    cap = {}
    orig = mon2.subprocess.run
    mon2.subprocess.run = lambda cmd, **kw: (cap.setdefault("cmd", cmd[-1]), types.SimpleNamespace(returncode=1, stdout=""))[1]
    mon2.Phase.guest_probe(types.SimpleNamespace(a=types.SimpleNamespace(seq="x")), 1765400000)
    mon2.subprocess.run = orig
    bindir = os.path.join(TOP, "gbin")
    os.makedirs(bindir)
    wr(os.path.join(bindir, "log"), "#!/bin/bash\necho 'Timestamp               Ty Process[PID:TID]'\necho 'log: Could not open the archive' >&2\nexit 1\n")
    wr(os.path.join(bindir, "date"), "#!/bin/bash\necho '2026-12-11 10:00:00'\n")
    for f in ("log", "date"):
        os.chmod(os.path.join(bindir, f), 0o755)
    c2 = cap["cmd"].replace("/usr/bin/log", f"{bindir}/log").replace("/bin/date", f"{bindir}/date").replace("/usr/bin/awk", "awk")
    rc2, out2 = sh(c2)
    g3 = subprocess.run(["bash", "-c", f"source {TOP}/r3defs.sh; printf '%s' \"$G_TPROBE\""], capture_output=True, text=True).stdout
    c3 = g3.replace("@EPOCH@", "1765400000").replace("/usr/bin/log", f"{bindir}/log").replace("/bin/date", f"{bindir}/date")
    p3 = subprocess.run(["bash", "-c", f"( {c3}\n) 2>/dev/null; echo END rc=$?"], capture_output=True, text=True, timeout=30)
    end3 = p3.stdout.strip().splitlines()[-1] if p3.stdout.strip() else ""
    case("F5", "a failed log show producer is a failed probe", rc2 == 0 and "HDR=1 TIMEOUTS=0" in out2,
         f"R2 probe pipeline rc {rc2}: {out2.splitlines()[0] if out2 else ''} (log show exited 1)",
         end3 == "END rc=1", f"R3 tprobe command: [{end3}] (gssh fails on END rc != 0)")
    wr(os.path.join(TOP, "tfinal.body"), "Timestamp               Ty Process[PID:TID]\n2026-12-11 10:20:00.0 E kernel[0:1] AppleParavirtGPU: Host command timeout\n")
    rc3 = mon3.logcount(types.SimpleNamespace(body=os.path.join(TOP, "tfinal.body"), pat="Host command timeout", icase=False,
                                              min=None, max=0, out=os.path.join(TOP, "tf.json")))
    r2src = open(os.path.join(R2, "l126-seq.sh")).read()
    case("F5", "end-of-arm timeout predicate since boot (R2: error/fault classes only, STATIC)",
         "guestlog" in r2src and "tfinal" not in r2src, "R2 guestlog collects classes; no zero-timeout check over the boot",
         rc3 == 3, f"R3 tfinal logcount rc {rc3} on one timeout line since boot")


# ======================================================================================================= finding 6
def f6():
    K = os.path.join(TOP, "f6")
    for d in ("bin", "arms/A1"):
        os.makedirs(os.path.join(K, d))
    sock = os.path.join(TOP, "f6.sock")
    srv = Server(sock)
    wr(os.path.join(K, "bin", "l126-seq.sh"),
       "#!/bin/bash\ncase \"$1 $2\" in 'ctl shot') T=$3; [ -e " + TOP + "/shot.fail.$T ] && exit 3; printf '\\x89PNG\\r\\n\\x1a\\nX\\n' > " + K + "/run-$T-half.png;;\n"
       "'gx wsrep') echo NEW_WS_REPORTS=0;; esac\nexit 0\n")
    os.chmod(os.path.join(K, "bin", "l126-seq.sh"), 0o755)
    open(os.path.join(TOP, "shot.fail.A1-sleep1"), "w").close()
    line = r2dry(80).replace("/root/uvg/l126", K).replace("/run/qdev-host/102-gpu0r/control.sock", sock).replace("sleep 10", "sleep 0")
    setf("srv.display", "on")
    rc2, _ = sh(line)
    fr = open(os.path.join(K, "arms", "A1", "sleep1-frame.txt")).read().strip()
    rc3 = mon3.frame(types.SimpleNamespace(pid=srv.pid, ctl=sock, expect="off", out=os.path.join(TOP, "fr.json")))
    case("F6", "the sleep fallback needs a parsed `ok <seq> off` from the bound endpoint", rc2 == 0,
         f"R2 sleep step rc {rc2} with the reply [{fr}]", rc3 == 3, f"R3 frame --expect off rc {rc3}")
    setf("srv.display", "off")
    rc3b = mon3.frame(types.SimpleNamespace(pid=srv.pid, ctl=sock, expect="off", out=os.path.join(TOP, "fr2.json")))
    q = holder()
    rc3c = mon3.frame(types.SimpleNamespace(pid=q.pid, ctl=sock, expect="off", out=os.path.join(TOP, "fr3.json")))
    case("F6", "the off reply counts only from the endpoint the bound PID holds (STATIC on the R2 side)", True, "R2: any socket transport",
         rc3b == 0 and rc3c == 3, f"R3 frame: bound pid rc {rc3b}, another pid rc {rc3c}")
    setf("srv.display", "on")
    for f in ("run-A1-sleep1-half.png", "run-A1-wake1-half.png"):
        if os.path.exists(os.path.join(K, f)):
            os.remove(os.path.join(K, f))
    wr(os.path.join(K, "arms", "A1", "guest-boot-epoch"), "1765400000\n")
    line = r2dry(82).replace("/root/uvg/l126", K).replace("sleep 5", "sleep 0")
    rc2, _ = sh(line)
    wr(os.path.join(TOP, "same1.png"), "\x89PNG\r\n\x1a\nsame\n")
    wr(os.path.join(TOP, "same2.png"), "\x89PNG\r\n\x1a\nsame\n")
    rc3, _ = sh(f"cmp -s {TOP}/same1.png {TOP}/same2.png; [ $? = 1 ]")
    rc3m, _ = sh(f"cmp -s {TOP}/same1.png {TOP}/absent.png; [ $? = 1 ]")
    rc3p = mon3.pngok(types.SimpleNamespace(file=os.path.join(TOP, "absent.png"), since=0))
    case("F6", "wake: two fresh valid captures and cmp status exactly 1", rc2 == 0,
         f"R2 wake step rc {rc2} with no sleep capture at all (`! cmp` on a missing file)",
         rc3 != 0 and rc3m != 0 and rc3p == 3, f"R3: identical captures rc {rc3}, missing capture rc {rc3m}, pngok on a missing file rc {rc3p}")
    r2t = open(os.path.join(R2, "l126-seq.sh")).read().split("wsrep)   T='", 1)[1].split("';;", 1)[0]
    c2 = r2t.replace("/usr/bin/find", "find").replace("/usr/bin/wc", "wc").replace("/usr/bin/awk", "awk").replace(
        "/Library/Logs/DiagnosticReports", os.path.join(TOP, "no-such-dir")).replace("$(/bin/date -r '\"$2\"' \"+%Y-%m-%d %H:%M:%S\")", "2026-12-11")
    rc2, out2 = sh(c2)
    wr(os.path.join(TOP, "ws.body"), "DIR /Library/Logs/DiagnosticReports present\nFINDRC /Library/Logs/DiagnosticReports 1\n"
                                     "DIR /Users/dima/Library/Logs/DiagnosticReports absent\n")
    rc3 = mon3.wsrep(types.SimpleNamespace(body=os.path.join(TOP, "ws.body"), out=os.path.join(TOP, "ws.json")))
    case("F6", "a failed report collection is not zero reports", rc2 == 0 and "NEW_WS_REPORTS=0" in out2,
         f"R2 report command rc {rc2}: {out2} (find failed on both directories)", rc3 == 3, f"R3 wsrep rc {rc3} on FINDRC 1")


SEQ3_DRY_VM103 = ""
try:
    p = subprocess.run(["bash", os.path.join(R3, "l126-seq.sh"), "arm", "A1"], capture_output=True, text=True,
                       env=dict(os.environ, SEQ_DRY="1"), timeout=30)
    SEQ3_DRY_VM103 = next(re.sub(r"^\[cap \d+s c\] ", "", x) for x in p.stdout.splitlines() if "qm status 103" in x)
    for fn in (f1, f2, f3, f4, f5, f6):
        fn()
finally:
    for p in KILL:
        try:
            os.killpg(p.pid, signal.SIGTERM) if p.poll() is None else None
        except OSError:
            p.kill()
print(f"SUMMARY {sum(res)}/{len(res)} cases RED on R2 and GREEN on R3 (temp {TOP} kept)")
sys.exit(0 if all(res) else 1)
