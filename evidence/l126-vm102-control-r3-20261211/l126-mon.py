#!/usr/bin/python3 -I
"""l126-mon.py R3 - lane L126 (2026-12-11): the run-owned, read-only monitor and record parsers of the VM 102 stock-0xeeee
INTx control.  R3 answers REWORK AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261211T092719Z findings 2-6 (finding 1 is the
sequence's).  It signals only its own children (its journalctl follower and its guest-probe subprocess), writes only under
the arm directory or the given --out, and never starts, stops or reconfigures a unit, a VM or a file outside them.

Modes
  arm        the arm-long monitor, from the watcher's readiness record through collection (finding 2): host checks every
             --poll-s (bound qdev-host PID/start, bound QEMU cmdline, the control endpoint held by the bound PID, stats
             with every required token, the owned watcher and serial invocations, trigger.txt/TRIGGERED/marker, both
             latches, the live journal follower); the guest timeout probe runs in its own thread with one boot-bound
             cursor and one failure count for the whole arm (finding 5), so a blocking probe never delays a host STOP.
             A STOP is written to ARMDIR/MON.STOP at once (the sequence polls it every second); exit 4.  ARMDIR/MON.END
             ends it (exit 0, or 4 if a STOP was recorded).
  ready      the watcher's readiness record: ONE start line naming this QEMU PID, this qdev-host PID and an INTID, then a
             heartbeat after it with the failure-counter token, a live watcher journal follower and E=1 (finding 2)
  score      per-phase windows from the arm's own sample/poll/journal records (finding 3) -> mon-<phase>.json and the
             acceptance record score.json (STOP status, burst exposure, C1, C4, wakes, panic telemetry)
  final      C3 on the phases valid in all four arms, process CPU paired with the same raise windows (finding 3)
  tuple-pin  S0: the stock boot tuple (QEMU exe and argv, firmware/DT/ROM content, the mutable disk/COW identity and the
             immutable backing identity), write-once, every input with its own capture status (finding 4)
  tuple-check  the bound boot against that pin, before workload (finding 4)
  argv       the effective qdev-host argv (R2, unchanged)
  gid drv irqs tools logcount wsrep errclasses   parsers of guest payload bodies (findings 4-6)
  frame pngok                                    the bound endpoint's frame reply; a fresh valid capture (finding 6)

Counter basis (R2, credited).  Each `raise_irq #N: intx asserts=A reasserts=R held=H suppressed=S [mapper_reasserts=M]`
line of the bound PID is one sample with the utime+stime of that PID read at its arrival.  C2a rate = dA/dN; dR and dM are
reported separately.  A window [first, last sample of a phase] is valid only with a successful stats poll at or before its
first sample and one at or after its last sample, every poll in between successful with one known intx_line_gen (the
generation only increments, at a device reset), every sample tagged with it, and no journal-follower loss inside it.
"""
import argparse
import hashlib
import json
import os
import re
import shlex
import signal
import socket
import stat
import subprocess
import sys
import threading
import time

MIN_N = 600                 # ten sampled intervals; below it a window is invalid
BURST_MIN_N = 1000          # burst exposure (R2, credited)
ABS_RATE = 3.0              # C2a absolute limit
REL_RATE = 1.5              # C2a relative limit against the selected matched A phase
C3_LIMIT = 1.10
C3_SPREAD = 0.10
C3_MIN_PHASES = 3
POLL_S = 5.0
GUEST_EVERY_S = 30.0
GUEST_FAIL_MAX = 3
GUEST_PROBE_CAP_S = 55.0    # the probe subprocess (the sequence's gssh inside is bounded at 40 s)
HB_MAX_AGE_S = 90.0         # intx-watch writes a heartbeat line every 60 s
ENDPOINT_EVERY = 12         # polls between two control-endpoint ownership checks (the first poll included)
HASH_MAX = 512 << 20        # immutable inputs up to this size are content-hashed; larger ones keep a stat identity
UNIT102 = "qdev-host-device@102-gpu0r.service"
RAISE_RE = re.compile(r"raise_irq #(\d+): intx asserts=(\d+) reasserts=(\d+) held=(\d+) suppressed=(\d+)"
                      r"(?: mapper_reasserts=(\d+))?")
ROUTE_RE = re.compile(r"irq: the client now triggers (\w+)")
STATS_REQ = ("irqs", "intx_trigger_index", "intx_line_gen", "intx_fail_total")
START_RE = re.compile(r"^\S+ start vm=(\S+) qemu_pid=(\S+) qdev_host_pid=(\S+) unit=(\S+) intid=(\S+) \(([^)]*)\)")
HB_RE = re.compile(r"^\S+ hb irqs=(\S+) dropped=(\S+) intx_fail_total=(\S+) intx_fail_open=(\S+) vgic=(\S+) "
                   r".* journal_lines=(\S+) guest=")
PANIC_RE = re.compile(rb"panic\(cpu \d+ caller|Debugger called: <panic>|Kernel panic")
UUID_RE = re.compile(r"[0-9A-Fa-f]{8}-(?:[0-9A-Fa-f]{4}-){3}[0-9A-Fa-f]{12}")
STOCK_BUNDLES = ("com.apple.driver.AppleParavirtGPUIOGPUFamily", "com.apple.iokit.AppleParavirtIOSurface")
BRIDGE_RE = re.compile(r"uniq-?vgpu|virgl", re.I)
RELRE = re.compile(r"uniq-?vgpu|qdev|IOAccel|IOGPU|IOAF|Metal|AGX|AppleParavirt|WindowServer|SkyLight|CoreDisplay|"
                   r"QuartzCore|CoreAnimation|IOMFB|IOMobileFramebuffer|AppleDisplay|DisplayServices", re.I)
GUEST_TOOLS = ("/usr/bin/osascript", "/usr/bin/pmset", "/usr/bin/caffeinate", "/usr/bin/log", "/bin/date",
               "/usr/bin/find", "/usr/bin/grep", "/usr/sbin/ioreg", "/usr/bin/kmutil", "/usr/sbin/sysctl",
               "/sbin/ifconfig", "/usr/bin/sw_vers", "/usr/bin/true")


def now():
    return time.time()


def iso(t=None):
    return time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(now() if t is None else t))


def dwrite(path, text, mode="w"):
    """a durable small record: written, flushed and fsynced (mode 'x' = write-once)"""
    with open(path, mode) as f:
        f.write(text)
        f.flush()
        os.fsync(f.fileno())


def wjson(path, obj, mode="w"):
    dwrite(path, json.dumps(obj, indent=1, sort_keys=True) + "\n", mode)


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


def proc_stat(pid):
    """(utime+stime ticks, starttime ticks) of pid, or None"""
    try:
        with open(f"/proc/{pid}/stat") as f:
            s = f.read()
    except OSError:
        return None
    rest = s[s.rindex(")") + 2:].split()
    return int(rest[11]) + int(rest[12]), int(rest[19])


def ctl_verb(path, verb):
    buf = b""
    try:
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
            s.settimeout(2.0)
            s.connect(path)
            s.sendall(verb.encode() + b"\n")
            while b"\n" not in buf and len(buf) < 8192:
                c = s.recv(4096)
                if not c:
                    break
                buf += c
    except OSError as e:
        return None, f"[{verb}: {e}]"
    line = buf.decode(errors="replace").splitlines()[0] if buf.strip() else ""
    if not line.startswith("ok "):
        return None, f"[{verb} reply {line[:200]!r}]"
    return line, None


def kv(line):
    return dict(x.split("=", 1) for x in line.split() if "=" in x)


def unit_show(unit):
    """one coherent observation: ActiveState, SubState, MainPID, Job, InvocationID, each exactly once; None = failed"""
    try:
        p = subprocess.run(["systemctl", "show", "-p", "ActiveState,SubState,MainPID,Job,InvocationID", unit],
                           capture_output=True, text=True, timeout=10)
    except (OSError, subprocess.TimeoutExpired):
        return None
    if p.returncode != 0:
        return None
    d = {}
    for line in p.stdout.splitlines():
        if "=" not in line:
            return None
        k, v = line.split("=", 1)
        if k in d:
            return None
        d[k] = v
    return d if set(d) == {"ActiveState", "SubState", "MainPID", "Job", "InvocationID"} else None


def endpoint_bound(pid, path):
    """the listening unix socket at path is held by pid (its inode in /proc/net/unix and in pid's fd table)"""
    try:
        ino = set()
        with open("/proc/net/unix", errors="surrogateescape") as f:     # abstract names may be any bytes
            next(f)
            for line in f:
                t = line.split()
                if len(t) >= 8 and t[7] == path and int(t[3], 16) & 0x10000:
                    ino.add(t[6])
        if not ino:
            return False, f"no listening socket at {path}"
        want = {f"socket:[{i}]" for i in ino}
        for fd in os.listdir(f"/proc/{pid}/fd"):
            try:
                if os.readlink(f"/proc/{pid}/fd/{fd}") in want:
                    return True, f"listener inode(s) {sorted(ino)} held by pid {pid}"
            except OSError:
                continue
        return False, f"listener inode(s) {sorted(ino)} not held by pid {pid}"
    except (OSError, ValueError, StopIteration) as e:
        return False, f"endpoint check failed: {e}"


def fail(msg, out=None, rec=None):
    print(f"FAIL: {msg}")
    if out:
        r = dict(rec or {})
        r.update(ok=False, why=msg)
        wjson(out, r)
    return 3


# ======================================================================================================= windows (finding 3)
def read_phases(d):
    """[(name, begin, end|None)] from the sequence's phases.tsv (begin/end lines)"""
    ph, order = {}, []
    try:
        with open(os.path.join(d, "phases.tsv")) as f:
            for line in f:
                t = line.rstrip("\n").split("\t")
                if len(t) != 3:
                    continue
                kind, name, ts = t[0], t[1], float(t[2])
                if kind == "begin" and name not in ph:
                    ph[name] = [ts, None]
                    order.append(name)
                elif kind == "end" and name in ph and ph[name][1] is None:
                    ph[name][1] = ts
    except OSError:
        pass
    return [(n, ph[n][0], ph[n][1]) for n in order]


def window(samples, polls, t0, t1, jlost=(), live=False, now_t=None):
    """samples (t, N, A, R, H, S, M|None, cpu, gen|None); polls (t, ok, gen, route, fail_total, irqs)"""
    s = [x for x in samples if t0 <= x[0] <= t1]
    if len(s) < 2:
        return None, "fewer than two raise samples"
    a, b = s[0], s[-1]
    dn = b[1] - a[1]
    if dn < MIN_N:
        return None, f"dN {dn} < {MIN_N}"
    before = [p for p in polls if p[0] <= a[0]]
    after = [p for p in polls if p[0] >= b[0]]
    if not before:
        return None, "no stats poll at or before the first sample (generation unknown at the window start)"
    if not after:
        return None, "no stats poll at or after the last sample (generation unknown at the window end)"
    pb, pa = before[-1], after[0]
    if live:
        oks = [p[0] for p in polls if p[1]]
        if not oks or now_t - oks[-1] > 2 * POLL_S + 1:
            return None, "stale: no successful stats poll in the last two poll intervals"
    span = [p for p in polls if pb[0] <= p[0] <= pa[0]]
    if not all(p[1] for p in span):
        return None, "a failed or incomplete stats poll inside the window"
    gens = {p[2] for p in span}
    if len(gens) != 1 or None in gens:
        return None, f"INTx line generation changed or unknown inside the window ({sorted(str(g) for g in gens)})"
    g = next(iter(gens))
    if any(x[8] != g for x in s):
        return None, "a raise sample carries another or an unknown generation"
    if any(pb[0] <= t <= pa[0] for t in jlost):
        return None, "the journal follower was lost inside the window"
    w = {"dN": dn, "dA": b[2] - a[2], "dR": b[3] - a[3], "dH": b[4] - a[4], "dS": b[5] - a[5],
         "dM": (b[6] - a[6]) if (a[6] is not None and b[6] is not None) else None,
         "dcpu_ticks": b[7] - a[7], "t0": a[0], "t1": b[0], "gen": g, "poll_before": pb[0], "poll_after": pa[0]}
    w["rate"] = w["dA"] / dn
    w["cpu_per_raise_ticks"] = w["dcpu_ticks"] / dn
    return w, None


def select_match(phase, dirs):
    """the first usable positive matched rate, in the given order; else an explicitly unscored comparison"""
    why = []
    for d in dirs or []:
        arm = os.path.basename(d.rstrip("/"))
        f = os.path.join(d, f"mon-{phase}.json")
        try:
            with open(f) as fh:
                j = json.load(fh)
        except (OSError, ValueError) as e:
            why.append(f"{arm}: no record ({e.__class__.__name__})")
            continue
        r = j.get("rate")
        if j.get("valid") is not True:
            why.append(f"{arm}: not valid ({j.get('why')})")
        elif isinstance(r, bool) or not isinstance(r, (int, float)) or not r > 0:
            why.append(f"{arm}: rate {r!r} is not positive")
        else:
            return {"arm": arm, "rate": r, "file": f}
    return {"arm": None, "rate": None, "unscored": "; ".join(why) or "no matched arm"}


def load_tsv(path):
    try:
        with open(path) as f:
            return [line.rstrip("\n").split("\t") for line in f if line.strip()]
    except OSError:
        return []


def num(x):
    return None if x in ("NA", "None", "") else x


def load_samples(d):
    out = []
    for t in load_tsv(os.path.join(d, "samples.tsv")):
        out.append((float(t[0]), int(t[1]), int(t[2]), int(t[3]), int(t[4]), int(t[5]),
                    None if num(t[6]) is None else int(t[6]), int(t[7]), num(t[8])))
    return out


def load_polls(d):
    out = []
    for t in load_tsv(os.path.join(d, "polls.tsv")):
        ok = t[1] == "1"
        out.append((float(t[0]), ok, num(t[2]) if ok else None, num(t[3]), num(t[4]),
                    int(t[5]) if ok and t[5].isdigit() else None))
    return out


def load_jlost(d):
    return [float(t[0]) for t in load_tsv(os.path.join(d, "jevents.tsv")) if len(t) > 1 and t[1] in ("eof", "lost")]


# ======================================================================================================= the arm monitor
class ArmMon:
    def __init__(self, a):
        self.a = a
        self.d = a.armdir
        self.lock = threading.Lock()
        self.stopev = threading.Event()
        self.stop_why = None
        self.samples, self.polls, self.jlost = [], [], []
        self.jproc = None
        self.gproc = None
        self.matches = {}
        self.ser_off = 0
        self.ser_tail = b""
        op = lambda n: open(os.path.join(self.d, n), "a", buffering=1)
        self.f_s, self.f_p, self.f_j = op("samples.tsv"), op("polls.tsv"), op("jevents.tsv")
        self.f_g, self.logf, self.raw = op("guest.tsv"), op("mon.log"), op("journal-raw.txt")
        try:
            with open(f"/proc/{a.qpid}/cmdline", "rb") as f:
                self.qcl = f.read()
        except OSError:
            self.qcl = None

    def say(self, msg):
        self.logf.write(f"{iso()} {self.a.arm}: {msg}\n")

    def stop(self, why):
        with self.lock:
            first = self.stop_why is None
            if first:
                self.stop_why = why
        if first:
            dwrite(os.path.join(self.d, "MON.STOP"), f"{iso()} {self.a.arm}: {why}\n", "a")
            self.say(f"STOP {why}")
        self.stopev.set()

    # ------------------------------------------------------------ the journal follower (one PID, live lines only)
    def journal(self):
        cmd = ["journalctl", "-f", "-n", "0", "-q", "-o", "cat", f"_SYSTEMD_UNIT={UNIT102}", f"_PID={self.a.pid}"]
        try:
            p = subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                 text=True, errors="replace")
        except OSError as e:
            self.jlost.append(now())
            self.stop(f"the journal follower did not start: {e}")
            return
        self.jproc = p
        self.f_j.write(f"{now():.6f}\tstart\t{p.pid}\n")
        for line in p.stdout:
            if self.stopev.is_set():
                break
            t = now()
            m = RAISE_RE.search(line)
            if not m and not ROUTE_RE.search(line):
                continue
            self.raw.write(f"{t:.6f}\t{line.rstrip()}\n")
            if not m:
                continue
            pc = proc_stat(self.a.pid)
            if pc is None or pc[1] != self.a.pstart:
                self.stop("the bound qdev-host process changed or exited")
                break
            with self.lock:
                g = self.polls[-1][2] if self.polls and self.polls[-1][1] else None
                row = (t, int(m.group(1)), int(m.group(2)), int(m.group(3)), int(m.group(4)), int(m.group(5)),
                       int(m.group(6)) if m.group(6) is not None else None, pc[0], g)
                self.samples.append(row)
            self.f_s.write("\t".join("NA" if x is None else (f"{x:.6f}" if isinstance(x, float) else str(x))
                                     for x in row) + "\n")
        if not self.stopev.is_set():
            rc = p.wait()
            t = now()
            self.jlost.append(t)
            self.f_j.write(f"{t:.6f}\teof\t{rc}\n")
            self.stop(f"the journal follower ended (EOF, rc {rc}): raise samples are no longer observable")

    # ------------------------------------------------------------ the guest timeout probe (own thread, finding 5)
    def guest(self):
        be = os.path.join(self.d, "guest-boot-epoch")
        cursor, fails = None, 0
        while not self.stopev.is_set():
            if cursor is None:
                try:
                    with open(be) as f:
                        v = f.read().strip()
                except OSError:
                    v = ""
                if not v.isdigit():
                    self.stopev.wait(1.0)
                    continue
                cursor = int(v)
                self.say(f"guest probes from the boot epoch {cursor} (one cursor and one failure count per boot)")
            t = now()
            n, gnow, err = self.probe(cursor)
            self.f_g.write(f"{t:.6f}\t{int(n is not None)}\t{n}\t{cursor}\t{gnow}\t{err or ''}\n")
            if self.stopev.is_set():
                break
            if n is None:
                fails += 1
                self.say(f"guest probe failed ({fails}/{GUEST_FAIL_MAX}): {err}")
                if fails >= GUEST_FAIL_MAX:
                    self.stop(f"{GUEST_FAIL_MAX} consecutive guest timeout probes failed (last: {err}): C4 not observable")
                    break
            else:
                fails = 0
                if n > 0:
                    self.stop(f"the guest logged Host command timeout ({n} line(s) since {cursor})")
                    break
                cursor = gnow - 5          # the next query overlaps this one by 5 s: no gap between probes
            self.stopev.wait(self.a.guest_every_s)

    def probe(self, cursor):
        try:
            self.gproc = subprocess.Popen([self.a.seq, "gx", "tprobe", str(cursor)], stdin=subprocess.DEVNULL,
                                          stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                                          errors="replace", start_new_session=True)
            out, er = self.gproc.communicate(timeout=GUEST_PROBE_CAP_S)
        except subprocess.TimeoutExpired:
            os.killpg(self.gproc.pid, signal.SIGKILL)
            self.gproc.wait()
            return None, None, f"the probe reached its {GUEST_PROBE_CAP_S:.0f} s cap"
        except OSError as e:
            return None, None, f"probe: {e}"
        if self.gproc.returncode != 0:
            return None, None, f"gx tprobe rc {self.gproc.returncode}: {er.strip()[-200:]}"
        return parse_tprobe(out)

    # ------------------------------------------------------------ host checks, every poll (finding 2)
    def poll_once(self, i):
        a, t = self.a, now()
        pc = proc_stat(a.pid)
        if pc is None or pc[1] != a.pstart:
            return self.stop("the bound qdev-host process changed or exited")
        try:
            with open(f"/proc/{a.qpid}/cmdline", "rb") as f:
                q = f.read()
        except OSError:
            q = None
        if self.qcl is None or q != self.qcl:
            return self.stop("the bound QEMU process exited or changed")
        if i % ENDPOINT_EVERY == 0:
            ok, why = endpoint_bound(a.pid, a.ctl)
            if not ok:
                return self.stop(f"the control endpoint is not the bound qdev-host's ({why})")
        line, err = ctl_verb(a.ctl, "stats")
        k = kv(line) if line is not None else {}
        if line is not None:
            miss = [x for x in STATS_REQ if x not in k]
            bad = [x for x in ("irqs", "intx_line_gen", "intx_fail_total") if x in k and not k[x].isdigit()]
            if miss or bad:
                line, err = None, f"[stats lacks {miss}, malformed {bad}]"
        if line is None:
            with self.lock:
                self.polls.append((t, False, None, None, None, None))
            self.f_p.write(f"{t:.6f}\t0\tNA\tNA\tNA\tNA\t{err}\n")
            return self.stop(f"stats unavailable {err}: the live stop rules and the window generation are not observable")
        with self.lock:
            self.polls.append((t, True, k["intx_line_gen"], k["intx_trigger_index"], k["intx_fail_total"],
                               int(k["irqs"])))
        self.f_p.write(f"{t:.6f}\t1\t{k['intx_line_gen']}\t{k['intx_trigger_index']}\t{k['intx_fail_total']}\t"
                       f"{k['irqs']}\t{line}\n")
        if k["intx_trigger_index"] != "intx":
            return self.stop(f"route is {k['intx_trigger_index']}, not intx (C1)")
        if k["intx_fail_total"] != "0":
            return self.stop(f"intx_fail_total={k['intx_fail_total']} (C2a)")
        if self.jproc is None or self.jproc.poll() is not None:
            return self.stop("the journal follower is not running")
        u = unit_show(a.watchunit)
        if not u or u["ActiveState"] != "active" or u["InvocationID"] != a.watchinv:
            return self.stop(f"the owned watcher {a.watchunit} is not its recorded active invocation {a.watchinv} ({u})")
        for n in ("trigger.txt", "TRIGGERED"):
            p = os.path.join(a.watchdir, n)
            if os.path.exists(p):
                try:
                    with open(p) as f:
                        first = f.readline().strip()
                except OSError:
                    first = "<unreadable>"
                return self.stop(f"intx-watch fired ({n}: {first[:300]})")
        if os.path.exists(a.marker):
            return self.stop("intx-watch fired (marker)")
        try:
            age = now() - os.path.getmtime(os.path.join(a.watchdir, "watch.log"))
        except OSError:
            return self.stop("intx-watch watch.log missing: coverage lost")
        if age > HB_MAX_AGE_S:
            return self.stop(f"intx-watch silent for {age:.0f} s: coverage lost")
        if a.serialunit:
            u = unit_show(a.serialunit)
            if not u or u["ActiveState"] != "active" or u["InvocationID"] != a.serialinv:
                return self.stop(f"the owned serial capture {a.serialunit} is not its recorded active invocation ({u})")
            try:
                with open(os.path.join(self.d, "serial.log"), "rb") as f:
                    f.seek(self.ser_off)
                    b = f.read()
            except OSError as e:
                return self.stop(f"the serial capture is unreadable: {e}")
            self.ser_off += len(b)
            buf = self.ser_tail + b
            if PANIC_RE.search(buf):
                return self.stop("panic text on the serial console")
            self.ser_tail = buf[-128:]
        for p in (a.panelstop, a.seqstop):
            if os.path.exists(p):
                return self.stop(f"{p} exists")
        self.live_check(t)

    def live_check(self, t):
        cur = [x for x in read_phases(self.d) if x[2] is None]
        if not cur:
            return
        name, b, _ = cur[-1]
        with self.lock:
            s, p, j = list(self.samples), list(self.polls), list(self.jlost)
        w, _ = window(s, p, b, t, j, live=True, now_t=t)
        if not w:
            return
        if w["rate"] > ABS_RATE:
            return self.stop(f"C2a absolute: {name} dA/dN {w['rate']:.3f} > {ABS_RATE} (dN {w['dN']})")
        if self.a.arm.startswith("B"):
            m = self.matches.get(name)
            if m is None:
                m = self.matches[name] = select_match(name, self.a.match_dir)
                self.say(f"{name}: relative match {m}")
            if m["arm"] and w["rate"] > REL_RATE * m["rate"]:
                return self.stop(f"C2a relative: {name} dA/dN {w['rate']:.3f} > {REL_RATE} x {m['arm']} {m['rate']:.3f}")

    def run(self):
        a = self.a
        threading.Thread(target=self.journal, daemon=True).start()
        t0 = now()
        while self.jproc is None and not self.stopev.is_set() and now() - t0 < 10:
            time.sleep(0.05)
        if self.jproc is None and not self.stopev.is_set():
            self.stop("the journal follower did not start within 10 s")
        if not a.no_guest:
            threading.Thread(target=self.guest, daemon=True).start()
        self.say(f"start pid={a.pid} pstart={a.pstart} qpid={a.qpid} watch={a.watchunit}/{a.watchinv} "
                 f"serial={a.serialunit or 'none'} match={a.match_dir}")
        i = 0
        while not self.stopev.is_set():
            if os.path.exists(os.path.join(self.d, "MON.END")):
                break
            self.poll_once(i)
            if i == 0 and not self.stopev.is_set():
                dwrite(os.path.join(self.d, "mon.ready"), f"{iso()} first poll complete\n", "x")
            i += 1
            self.stopev.wait(a.poll_s)
        self.stopev.set()
        for p in (self.jproc, self.gproc):
            if p is not None and p.poll() is None:
                try:
                    os.killpg(p.pid, signal.SIGTERM) if p is self.gproc else p.terminate()
                    p.wait(5)
                except (OSError, subprocess.TimeoutExpired):
                    p.kill()
        wjson(os.path.join(self.d, "mon-arm.json"),
              {"arm": a.arm, "pid": a.pid, "pstart": a.pstart, "qpid": a.qpid, "samples": len(self.samples),
               "polls": len(self.polls), "stop": self.stop_why, "ended": iso()})
        self.say(f"end stop={self.stop_why}")
        return 4 if self.stop_why else 0


def parse_tprobe(out):
    """the sequence's tprobe body: GNOW=<epoch>, the compact log header, entries; -> (n, gnow, err)"""
    lines = out.splitlines()
    if len(lines) < 2:
        return None, None, "tprobe: no GNOW and header"
    m = re.fullmatch(r"GNOW=(\d+)", lines[0])
    if not m:
        return None, None, f"tprobe: first line {lines[0][:80]!r} is not GNOW=<epoch>"
    if not lines[1].startswith("Timestamp"):
        return None, None, "tprobe: no compact log header"
    return sum("Host command timeout" in x for x in lines[2:]), int(m.group(1)), None


# ======================================================================================================= ready (finding 2)
def ready(a):
    t_end, why = now() + a.timeout, "no start record yet"
    while True:
        try:
            with open(a.watchlog, errors="replace") as f:
                lines = f.read().splitlines()
        except OSError as e:
            lines, why = [], f"watch.log unreadable: {e}"
        start = None
        for ln in lines:
            if start is None:
                m = START_RE.match(ln)
                if m:
                    vm, qp, dp, unit, intid, how = m.groups()
                    if vm != "102" or qp != str(a.qpid) or dp != str(a.pid) or not intid.isdigit():
                        return fail(f"the watcher's start record is not this boot (want qemu {a.qpid} qdev-host "
                                    f"{a.pid} and an INTID): {ln}", a.out)
                    start = {"line": ln, "intid": int(intid), "how": how, "unit": unit}
                elif " start: VM " in ln or "exit without trigger" in ln or " TRIGGER " in ln:
                    return fail(f"the watcher ended or fired before its start record: {ln}", a.out)
                continue
            if "exit without trigger" in ln or " TRIGGER " in ln:
                return fail(f"the watcher ended or fired: {ln}", a.out)
            m = HB_RE.match(ln)
            if not m:
                continue
            irqs, dropped, ft, fo, vg, jl = m.groups()
            if not (ft.isdigit() and fo.isdigit()):
                return fail(f"a heartbeat without the failure-counter tokens: {ln}", a.out)
            if ft != "0" or fo != "0":
                return fail(f"a heartbeat with INTx trigger failures: {ln}", a.out)
            if not (jl.isdigit() and int(jl) >= 1):
                return fail(f"the watcher's journal follower has delivered nothing: {ln}", a.out)
            if re.fullmatch(r"[01]{7}", vg) and vg[3] == "1":       # PLAEHCG: E is the fourth bit
                rec = {"ok": True, "start": start, "hb": ln, "vgic": vg, "qpid": a.qpid, "pid": a.pid}
                wjson(a.out, rec, "x")
                print(f"READY: {start['line']}\n       {ln}")
                return 0
            why = f"heartbeat without E=1 yet ({vg})"
        if start is None and lines:
            why = "no start record yet"
        if now() >= t_end:
            return fail(f"no readiness within {a.timeout:.0f} s: {why}", a.out)
        time.sleep(1.0)


# ======================================================================================================= score/final (finding 3)
def readfirst(path):
    try:
        with open(path) as f:
            return f.read().strip()
    except OSError:
        return None


def rjson(path):
    try:
        with open(path) as f:
            return json.load(f)
    except (OSError, ValueError):
        return None


def score(a):
    d = a.armdir
    S, P, J = load_samples(d), load_polls(d), load_jlost(d)
    rows = {}
    for name, b, e in read_phases(d):
        if e is None:
            j = {"arm": a.arm, "phase": name, "begin": b, "end": None, "valid": False, "why": "the phase has no end mark"}
            w, why = None, j["why"]
        else:
            w, why = window(S, P, b, e, J)
            j = {"arm": a.arm, "phase": name, "begin": b, "end": e, "valid": w is not None, "why": why}
        if w:
            j.update(w)
            j["abs"] = "pass" if w["rate"] <= ABS_RATE else "fail"
        if a.arm.startswith("B"):
            m = select_match(name, a.match_dir)
            j["rel_match"] = m
            if w and m["arm"]:
                j["rel"] = {"ratio": w["rate"] / m["rate"], "limit": REL_RATE,
                            "result": "pass" if w["rate"] <= REL_RATE * m["rate"] else "fail"}
            else:
                j["rel"] = {"result": "unscored", "why": why if not w else m["unscored"]}
        if name.startswith("burst"):
            j["exposure"] = ("ok" if w and w["dN"] >= BURST_MIN_N
                             else f"MEASUREMENT_HARNESS: burst {'dN %d < %d' % (w['dN'], BURST_MIN_N) if w else why}")
        wjson(os.path.join(d, f"mon-{name}.json"), j)
        rows[name] = j
    stops = readfirst(os.path.join(d, "MON.STOP"))
    latch = readfirst(a.seqstop) if a.seqstop else None
    serial = os.path.exists(os.path.join(d, "own-serial"))
    acc = {
        "arm": a.arm,
        "stop": {"monitor": stops, "sequence_latch": latch, "stopped": bool(stops or latch)},
        "phases": rows,
        "c2a_abs": {n: r.get("abs", "unscored") for n, r in rows.items()},
        "c2a_rel": {n: r["rel"] for n, r in rows.items() if "rel" in r},
        "burst_exposure": {n: r["exposure"] for n, r in rows.items() if "exposure" in r},
        "c1": {"ready": rjson(os.path.join(d, "ready.json")), "route_lines": readfirst(os.path.join(d, "c1-route.n"))},
        "tuple": (rjson(os.path.join(d, "tuple.json")) or {}).get("ok"),
        "guest": {k: (rjson(os.path.join(d, f"guest-{k}.json")) or {}).get("ok")
                  for k in ("id", "drv", "irqs", "tools", "pred")},
        "c4": {"final_since_boot": rjson(os.path.join(d, "c4-final.json")),
               "live_probes": load_tsv(os.path.join(d, "guest.tsv"))[-3:]},
        "wakes": {c: {"ok": os.path.exists(os.path.join(d, f"wake{c}.ok")),
                      "sleep_evidence": readfirst(os.path.join(d, f"sleep{c}.kind")),
                      "sleep_frame": rjson(os.path.join(d, f"sleep{c}-frame.json")),
                      "wake_frame": rjson(os.path.join(d, f"wake{c}-frame.json")),
                      "round_trip": readfirst(os.path.join(d, f"wake{c}-rt.txt")),
                      "ws_reports": rjson(os.path.join(d, f"wake{c}-wsrep.json"))} for c in ("1", "2")},
        "graphics_error_fault_classes": rjson(os.path.join(d, "errlog-classes.json")),
        "panic_telemetry": ("serial console capture (owned invocation; panic text is a monitor STOP)" if serial else
                            "unavailable: VM 102 has no serial socket (S0); evidence qualified to the observed QEMU "
                            "process, the qdev-host process and the guest probes"),
    }
    wjson(os.path.join(d, "score.json"), acc)
    print(json.dumps({"arm": a.arm, "stopped": acc["stop"]["stopped"], "abs": acc["c2a_abs"],
                      "exposure": acc["burst_exposure"]}, sort_keys=True))
    return 0


def final(a):
    arms = ("A1", "B1", "A2", "B2")
    sc = {x: rjson(os.path.join(a.ad, x, "score.json")) for x in arms}
    out = {"arms": {x: (None if sc[x] is None else {"stopped": sc[x]["stop"]["stopped"]}) for x in arms}}
    missing = [x for x in arms if sc[x] is None]
    if missing:
        out["c3"] = {"result": "INCONCLUSIVE", "why": f"no score for {missing}"}
    else:
        valid = {x: {n for n, r in sc[x]["phases"].items() if r.get("valid")} for x in arms}
        common = sorted(set.intersection(*valid.values()))
        R = {}
        for x in arms:
            dn = sum(sc[x]["phases"][n]["dN"] for n in common)
            dc = sum(sc[x]["phases"][n]["dcpu_ticks"] for n in common)
            R[x] = dc / dn if dn else None
        c3 = {"common_phases": common, "R_ticks_per_raise": R, "limit": C3_LIMIT, "spread_max": C3_SPREAD}
        if len(common) < C3_MIN_PHASES or None in R.values():
            c3.update(result="INCONCLUSIVE", why=f"{len(common)} phases valid in all four arms (< {C3_MIN_PHASES})")
        else:
            ra = max(R["A1"], R["A2"])
            mean = (R["A1"] + R["A2"]) / 2
            sp = abs(R["A1"] - R["A2"]) / mean if mean > 0 else None
            c3.update(R_A=ra, spread=sp)
            hi = [R[x] > C3_LIMIT * ra for x in ("B1", "B2")]
            if sp is None or sp > C3_SPREAD:
                c3.update(result="INCONCLUSIVE", why=f"A spread {sp} > {C3_SPREAD} (A's own noise exceeds the limit)")
            elif not any(hi):
                c3.update(result="PASS")
            elif all(hi):
                c3.update(result="EXCEEDED")
            else:
                c3.update(result="INCONCLUSIVE", why="mixed B arms")
        out["c3"] = c3
    wjson(os.path.join(a.ad, "final.json"), out)
    print(json.dumps(out["c3"], sort_keys=True))
    return 0


# ======================================================================================================= tuple (finding 4)
def split_opts(s):
    parts, cur, i = [], "", 0
    while i < len(s):
        if s[i] == ",":
            if s[i + 1:i + 2] == ",":
                cur += ","
                i += 2
                continue
            parts.append(cur)
            cur = ""
        else:
            cur += s[i]
        i += 1
    parts.append(cur)
    return parts


def opts(s):
    return dict(p.split("=", 1) for p in split_opts(s) if "=" in p)


def json_files(o, ro=False, out=None):
    out = [] if out is None else out
    if isinstance(o, dict):
        r = ro or o.get("read-only") is True
        if isinstance(o.get("filename"), str):
            out.append((o["filename"], r))
        for v in o.values():
            json_files(v, r, out)
    elif isinstance(o, list):
        for v in o:
            json_files(v, ro, out)
    return out


def truthy(v):
    return v in ("on", "true", "yes", "1")


def argv_refs(argv):
    """[(path, role)]: fw (immutable firmware/DT/ROM), ro (an immutable read-only drive), vars (mutable firmware vars),
    disk (a mutable disk top / COW); QEMU's own option syntax (',,' = a literal comma) and -blockdev/-device JSON"""
    refs, i = [], 0
    ldirs = [argv[j + 1] for j in range(len(argv) - 1) if argv[j] == "-L"]
    while i < len(argv):
        t, v = argv[i], argv[i + 1] if i + 1 < len(argv) else None
        if v is None:
            break
        if t in ("-bios", "-dtb", "-kernel", "-initrd"):
            refs.append((v, "fw"))
        elif t == "-readconfig":
            refs.append((v, "cfg"))           # VM 102: the qdev-host tb/mem configs (content identity: may be rewritten)
        elif t == "-drive":
            d = opts(v)
            f = d.get("file")
            if f:
                if d.get("if") == "pflash":
                    refs.append((f, "fw" if truthy(d.get("readonly", "")) else "vars"))
                elif d.get("media") == "cdrom" or truthy(d.get("readonly", "")):
                    refs.append((f, "ro"))
                else:
                    refs.append((f, "disk"))
        elif t == "-blockdev":
            if v.lstrip().startswith("{"):
                for fn, ro in json_files(json.loads(v)):
                    refs.append((fn, "ro" if ro else "disk"))
            else:
                d = opts(v)
                f = d.get("filename") or d.get("file.filename")
                if f:
                    refs.append((f, "ro" if truthy(d.get("read-only", "")) else "disk"))
        elif t == "-device":
            rf = json.loads(v).get("romfile") if v.lstrip().startswith("{") else opts(v).get("romfile")
            if rf:
                if not rf.startswith("/"):
                    cand = [os.path.join(x, rf) for x in ldirs + ["/usr/share/kvm", "/usr/share/qemu"]]
                    rf = next((c for c in cand if os.path.exists(c)), "UNRESOLVED:" + rf)
                refs.append((rf, "fw"))
        else:
            i += 1
            continue
        i += 2
    seen, out = set(), []
    for r in refs:
        if r not in seen:
            seen.add(r)
            out.append(r)
    return out


def immut_id(path):
    st = os.stat(path)
    r = {"path": path, "real": os.path.realpath(path), "dev": st.st_dev, "ino": st.st_ino}
    if stat.S_ISREG(st.st_mode):
        r.update(kind="file", size=st.st_size, mtime_ns=st.st_mtime_ns)
        r["sha256"] = sha256(path) if st.st_size <= HASH_MAX else None
        r["content"] = "sha256" if r["sha256"] else f"stat identity only ({st.st_size} bytes > {HASH_MAX})"
    elif stat.S_ISBLK(st.st_mode):
        r.update(kind="block", rdev=st.st_rdev, content="block device identity (rdev)")
    else:
        raise ValueError(f"{path}: not a regular file or block device")
    return r


def qimg_chain(path):
    p = subprocess.run(["qemu-img", "info", "-U", "--backing-chain", "--output=json", path], capture_output=True,
                       text=True, timeout=60)
    if p.returncode != 0:
        raise ValueError(f"qemu-img info {path}: rc {p.returncode} {p.stderr.strip()[:200]}")
    ch = json.loads(p.stdout)
    if isinstance(ch, dict):
        ch = [ch]
    if not ch or os.path.realpath(ch[0].get("filename", "")) != os.path.realpath(path):
        raise ValueError(f"qemu-img info {path}: the chain does not start at the disk")
    return ch


def ref_id(path, role):
    if path.startswith("UNRESOLVED:"):
        raise ValueError(f"the ROM {path[11:]} is not found in -L, /usr/share/kvm or /usr/share/qemu")
    if role in ("fw", "ro", "cfg"):
        r = immut_id(path)
        r.update(role=role, identity="content" if role == "cfg" else "immutable")
        if role == "cfg" and not r.get("sha256"):
            raise ValueError(f"{path}: a -readconfig input must be content-hashed")
        return r
    st = os.stat(path)
    r = {"path": path, "real": os.path.realpath(path), "role": role, "identity": "mutable", "dev": st.st_dev,
         "ino": st.st_ino}
    if stat.S_ISBLK(st.st_mode):
        r.update(kind="block", rdev=st.st_rdev)
    elif stat.S_ISREG(st.st_mode):
        r["kind"] = "file"
        ch = qimg_chain(path)
        r["format"] = ch[0].get("format")
        r["backing_ref"] = ch[0].get("backing-filename")
        r["backing"] = []
        for e in ch[1:]:
            b = immut_id(e["filename"])
            b.update(format=e.get("format"), identity="immutable backing")
            r["backing"].append(b)
    else:
        raise ValueError(f"{path}: not a regular file or block device")
    return r


def run_ok(cmd, timeout=60):
    p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
    if p.returncode != 0:
        raise ValueError(f"{' '.join(cmd)}: rc {p.returncode} {p.stderr.strip()[:200]}")
    return p.stdout


CONF_DISK = re.compile(r"^((?:efidisk|virtio|scsi|sata|ide)\d+): (\S+)", re.M)


def conf_disks(cfg, argv, refs, errs):
    """every disk VM 102's qm config attaches (efidiskN/virtioN/scsiN/sataN/ideN; a cdrom is not a disk) must be the
    QEMU command line's PVE drive id=drive-<key>, with the volume's own file name, and resolved in refs: a configured
    disk the command line does not carry, or carries from another volume, fails the pin"""
    out, have = [], {r["path"]: r for r in refs}
    drives = {}
    for j in range(len(argv) - 1):
        if argv[j] == "-drive":
            d = opts(argv[j + 1])
            if d.get("id", "").startswith("drive-"):
                drives[d["id"][6:]] = d
    for key, val in CONF_DISK.findall(cfg):
        vol, o = val.split(",", 1)[0], opts(val)
        if o.get("media") == "cdrom" or vol == "none":
            continue
        want = os.path.basename(vol.split(":", 1)[1] if ":" in vol and not vol.startswith("/") else vol)
        d = drives.get(key)
        f = d.get("file") if d else None
        if not f:
            errs.append(f"configured disk {key} ({vol}) has no -drive id=drive-{key} with a file in the QEMU command line")
        elif os.path.basename(f) != want:
            errs.append(f"configured disk {key} ({vol}) is drive file {f}: not the volume {want}")
        elif f not in have:
            errs.append(f"configured disk {key} ({vol}) file {f} was not resolved")
        else:
            out.append({"key": key, "volume": vol, "file": f, "role": have[f]["role"]})
    return out, errs


def tuple_pin(a):
    errs, rec = [], {"vmid": a.vmid}
    try:
        cfg = run_ok(["qm", "config", a.vmid])
        rec["qm_config"] = cfg
        m = re.search(r"^serial0: (\S+)", cfg, re.M)
        rec["serial0"] = m.group(1) if m else "none"
        argv = shlex.split(run_ok(["qm", "showcmd", a.vmid]))
        if not argv or not os.path.basename(argv[0]).startswith(("qemu-system-aarch64", "kvm")):
            raise ValueError(f"qm showcmd: argv[0] {argv[:1]} is not a QEMU binary")
        rec["argv"] = argv
        rec["qemu_path"] = os.path.realpath(argv[0])
        rec["qemu_sha256"] = sha256(rec["qemu_path"])
    except (OSError, ValueError, subprocess.TimeoutExpired) as e:
        return fail(f"S0 tuple: {e}")
    try:                                   # recorded, not gating: the pin is the executable's content
        p = subprocess.run(["dpkg-query", "-S", rec["qemu_path"]], capture_output=True, text=True, timeout=30)
        rec["qemu_pkg"] = p.stdout.strip() if p.returncode == 0 else f"unowned or unknown (dpkg-query rc {p.returncode})"
    except (OSError, subprocess.TimeoutExpired) as e:
        rec["qemu_pkg"] = f"unknown ({e})"
    refs = argv_refs(rec["argv"])
    rec["refs"] = []
    for path, role in refs:
        try:
            rec["refs"].append(ref_id(path, role))
        except (OSError, ValueError, subprocess.TimeoutExpired) as e:
            errs.append(f"{role} {path}: {e}")
    if not any(r["role"] == "disk" for r in rec["refs"]):
        errs.append("no disk in the QEMU command line (a missing disk match is a failure, not an empty chain)")
    rec["conf_disks"], errs = conf_disks(rec["qm_config"], rec["argv"], rec["refs"], errs)
    if errs:
        for e in errs:
            print(f"FAIL: {e}")
        return 3
    rec["ok"] = True
    try:
        wjson(a.out, rec, "x")
    except FileExistsError:
        return fail(f"{a.out} exists (the S0 tuple is write-once)")
    for r in rec["refs"]:
        print(f"PIN {r['role']:5} {r['identity']:9} {r['path']} {r.get('sha256') or r.get('content') or r.get('kind')}"
              f"{'' if r['identity'] != 'mutable' or r['kind'] != 'file' else ' format=%s backing=%s' % (r['format'], [b['path'] for b in r['backing']])}")
    print(f"PIN qemu {rec['qemu_path']} {rec['qemu_sha256']} ({rec['qemu_pkg']}); argv {len(rec['argv'])} tokens; "
          f"serial0={rec['serial0']}")
    return 0


def same(pin, cur, keys):
    return [k for k in keys if pin.get(k) != cur.get(k)]


def tuple_check(a):
    pin = rjson(a.pin)
    if not pin or pin.get("ok") is not True:
        return fail(f"no valid S0 tuple pin at {a.pin}", a.out)
    res, errs = {"pin": a.pin, "qpid": a.qpid}, []
    try:
        exe = os.readlink(f"/proc/{a.qpid}/exe")
        res["exe"] = exe
        if exe != pin["qemu_path"]:
            errs.append(f"QEMU exe {exe} is not the pinned {pin['qemu_path']}")
        if sha256(f"/proc/{a.qpid}/exe") != pin["qemu_sha256"]:
            errs.append("the running QEMU executable does not hash to the S0 pin")
        with open(f"/proc/{a.qpid}/cmdline", "rb") as f:
            live = [x.decode(errors="replace") for x in f.read().split(b"\0")]
        if live and live[-1] == "":
            live = live[:-1]
        res["argv_tokens"] = len(live)
        if live != pin["argv"]:
            k = next((i for i in range(min(len(live), len(pin["argv"]))) if live[i] != pin["argv"][i]),
                     min(len(live), len(pin["argv"])))
            errs.append(f"the running QEMU argv differs from the S0 showcmd at token {k}: live "
                        f"{live[k:k + 2]} pinned {pin['argv'][k:k + 2]} ({len(live)} vs {len(pin['argv'])} tokens)")
    except OSError as e:
        errs.append(f"QEMU pid {a.qpid}: {e}")
    res["refs"] = []
    for p in pin["refs"]:
        try:
            c = ref_id(p["path"], p["role"])
        except (OSError, ValueError, subprocess.TimeoutExpired) as e:
            errs.append(f"{p['role']} {p['path']}: {e}")
            continue
        if p["identity"] == "content":
            keys = ["real", "kind", "size", "sha256"]
        else:
            keys = ["real", "dev", "ino", "kind"] + (["size", "mtime_ns", "sha256"] if p["identity"] == "immutable" and
                                                     p["kind"] == "file" else []) + (["rdev"] if p["kind"] == "block" else [])
        d = same(p, c, keys)
        if p["identity"] == "mutable" and p["kind"] == "file":
            d += same(p, c, ["format", "backing_ref"])
            if len(p["backing"]) != len(c["backing"]):
                d.append("backing chain length")
            else:
                for pb, cb in zip(p["backing"], c["backing"]):
                    d += [f"backing {pb['path']} {k}" for k in same(pb, cb, ["path", "real", "dev", "ino", "size",
                                                                                "mtime_ns", "sha256", "format"])]
        res["refs"].append({"path": p["path"], "role": p["role"], "identity": p["identity"], "diff": d})
        if d:
            errs.append(f"{p['role']} {p['path']}: {d} differ from the S0 pin")
    res["errors"] = errs
    res["ok"] = not errs
    wjson(a.out, res, "x")
    for e in errs:
        print(f"FAIL: {e}")
    if errs:
        return 3
    print(f"TUPLE OK: QEMU pid {a.qpid} exe and {res['argv_tokens']} argv tokens equal the S0 pin; "
          f"{len(res['refs'])} inputs unchanged (immutable content/identity, mutable top identity and chain)")
    return 0


# ======================================================================================================= R2 argv (unchanged)
def argv_check(a):
    src = None
    for line in open(a.dropin):
        if re.match(r"^\s*ExecStart\s*=\s*\S", line):
            if src is not None:
                print("ARGV FAIL: more than one ExecStart=<command> line")
                return 3
            src = line.split("=", 1)[1].strip()
    if not src or src[0] in "-@+!:":
        print(f"ARGV FAIL: the ExecStart line is missing or has a prefix [{(src or '')[:1]}]")
        return 3
    old = set(re.findall(r"/opt/uniq-vgpu/main-package-[^/ ]*SMOKE-22", src))
    if len(old) != 1:
        print("ARGV FAIL: the SMOKE-22 package dir is not unique on the 62 ExecStart line")
        return 3
    exp = shlex.split(src.replace(old.pop(), a.pkg))
    try:
        with open(f"/proc/{a.pid}/cmdline", "rb") as f:
            got = [x.decode() for x in f.read().split(b"\0") if x]
    except OSError as e:
        print(f"ARGV FAIL: {e}")
        return 3
    req = ["device-id=0xeeee", "irq=intx", "--kms-standby", "--display-bus", "--qemu-qmp"]
    miss = [r for r in req if not any(r in t for t in got)]
    if got != exp or miss:
        print(f"ARGV FAIL: live {got}\nexpected {exp}\nmissing {miss}")
        return 3
    print(f"ARGV OK: {len(got)} tokens; stock 0xeeee, irq=intx, QSM bus/qmp and --kms-standby present; package {a.pkg}")
    return 0


# ======================================================================================================= guest bodies
def body(path):
    with open(path, errors="replace") as f:
        return f.read().splitlines()


def gid(a):
    try:
        L = body(a.body)
    except OSError as e:
        return fail(f"id body: {e}", a.out)
    one = {}
    for k in ("BUILD", "BOOTUUID", "BOOTTIME"):
        v = [x[len(k) + 1:] for x in L if x.startswith(k + "=")]
        if len(v) != 1:
            return fail(f"{k} appears {len(v)} times in the id body (want 1)", a.out)
        one[k] = v[0]
    macs = [m.group(1).lower() for m in (re.match(r"^\s+ether ([0-9A-Fa-f:]{17})\b", x) for x in L) if m]
    rec = {"build": one["BUILD"], "boot_uuid": one["BOOTUUID"], "macs": macs}
    if one["BUILD"] != a.build:
        return fail(f"guest build {one['BUILD']!r} is not the pinned {a.build!r}", a.out, rec)
    if not UUID_RE.fullmatch(one["BOOTUUID"]):
        return fail(f"boot session UUID {one['BOOTUUID']!r} is not a UUID", a.out, rec)
    m = re.search(r"\{ sec = (\d+), usec = (\d+) \}", one["BOOTTIME"])
    if not m:
        return fail(f"kern.boottime {one['BOOTTIME']!r} has no sec value", a.out, rec)
    rec["boot_epoch"] = int(m.group(1))
    mac = (a.mac or "").lower()
    if not re.fullmatch(r"(?:[0-9a-f]{2}:){5}[0-9a-f]{2}", mac):
        return fail(f"the configured VM 102 MAC [{a.mac}] is empty or malformed", a.out, rec)
    if mac not in macs:
        return fail(f"the configured MAC {mac} is not among the guest's interfaces {macs}", a.out, rec)
    for p in a.prev or []:
        j = rjson(p)
        if j and j.get("boot_uuid") == one["BOOTUUID"]:
            return fail(f"boot session UUID {one['BOOTUUID']} repeats {p}: not a fresh boot", a.out, rec)
    rec["ok"] = True
    wjson(a.out, rec, "x")
    dwrite(a.epoch_out, f"{rec['boot_epoch']}\n", "x")
    print(f"GUEST ID OK: build {rec['build']} boot {rec['boot_uuid']} epoch {rec['boot_epoch']} mac {mac}")
    return 0


def drv(a):
    try:
        L = body(a.body)
    except OSError as e:
        return fail(f"kmutil body: {e}", a.out)
    rec = {"bundles": {}, "bridge_lines": [x for x in L if BRIDGE_RE.search(x)]}
    for b in STOCK_BUNDLES:
        hits = [x for x in L if b in x.split()]
        if len(hits) != 1:
            return fail(f"{b}: {len(hits)} loaded entries (want exactly 1)", a.out, rec)
        u = UUID_RE.search(hits[0])
        rec["bundles"][b] = {"line": hits[0].strip(), "uuid": u.group(0) if u else None}
    if rec["bridge_lines"]:
        return fail(f"a uniq-vgpu/virgl bundle is loaded: {rec['bridge_lines'][:3]}", a.out, rec)
    if a.pin and os.path.exists(a.pin):
        p = rjson(a.pin)
        if not p or {k: v["uuid"] for k, v in p["bundles"].items()} != {k: v["uuid"] for k, v in rec["bundles"].items()}:
            return fail(f"the stock bundle UUIDs differ from the first boot's {a.pin}", a.out, rec)
    rec["ok"] = True
    wjson(a.out, rec, "x")
    if a.pin and not os.path.exists(a.pin):
        wjson(a.pin, rec, "x")
    print("STOCK DRIVER OK: " + "; ".join(f"{k} {v['uuid']}" for k, v in rec["bundles"].items()) + "; no bridge bundle")
    return 0


def ioreg_nub(path, name, child):
    L = body(path)
    objs, cur = [], None
    for x in L:
        m = re.match(r"^([\s|]*)\+-o (\S+?)(?:@\S*)?\s+<class (\w+),", x)
        if m:
            cur = {"depth": len(m.group(1)), "name": m.group(2), "class": m.group(3), "props": {}}
            objs.append(cur)
            continue
        m = re.match(r'^[\s|]*"(IOInterruptSpecifiers|IOInterruptControllers)" = (.+)$', x)
        if m and cur is not None:
            cur["props"][m.group(1)] = m.group(2).strip()
    if not objs or objs[0]["name"] != name:
        raise ValueError(f"the ioreg output does not start at the {name} nub")
    roots = [o for o in objs if o["depth"] == objs[0]["depth"]]
    if len(roots) != 1:
        raise ValueError(f"{len(roots)} {name} nubs (want 1)")
    sp, ct = objs[0]["props"].get("IOInterruptSpecifiers"), objs[0]["props"].get("IOInterruptControllers")
    if not sp or sp in ("()", "( )") or not ct or ct in ("()", "( )"):
        raise ValueError(f"{name}: IOInterruptSpecifiers [{sp}] / IOInterruptControllers [{ct}] missing or empty")
    if not any(o["class"] == child for o in objs[1:]):
        raise ValueError(f"{name}: no {child} child (the stock driver is not attached)")
    return {"specifiers": sp, "controllers": ct, "child": child}


def irqs(a):
    rec = {}
    try:
        rec["gfx"] = ioreg_nub(a.gfx, "gfx", "AppleParavirtGPU")
        rec["iosurface-mapper"] = ioreg_nub(a.map, "iosurface-mapper", "IOSurfaceParavirtMapperDevice")
    except (OSError, ValueError) as e:
        return fail(str(e), a.out, rec)
    rec["shared"] = rec["gfx"]["specifiers"] == rec["iosurface-mapper"]["specifiers"]
    if a.pin and os.path.exists(a.pin):
        p = rjson(a.pin)
        if not p or {k: p[k] for k in ("gfx", "iosurface-mapper")} != {k: rec[k] for k in ("gfx", "iosurface-mapper")}:
            return fail(f"the interrupt specifiers/controllers differ from the first boot's {a.pin}", a.out, rec)
    rec["ok"] = True
    wjson(a.out, rec, "x")
    if a.pin and not os.path.exists(a.pin):
        wjson(a.pin, rec, "x")
    print(f"GUEST IRQ OK: gfx {rec['gfx']['specifiers']} {rec['gfx']['controllers']}; iosurface-mapper "
          f"{rec['iosurface-mapper']['specifiers']} (same specifier: {rec['shared']})")
    return 0


def tools(a):
    try:
        L = body(a.body)
    except OSError as e:
        return fail(f"tools body: {e}", a.out)
    got = {}
    for x in L:
        m = re.fullmatch(r"([0-9a-f]{64})  (/\S+)", x)
        if not m:
            return fail(f"an unexpected line in the tool digests: {x[:120]!r}", a.out)
        if m.group(2) in got:
            return fail(f"{m.group(2)} digested twice", a.out)
        got[m.group(2)] = m.group(1)
    if sorted(got) != sorted(GUEST_TOOLS):
        return fail(f"tool digest set {sorted(got)} is not the expected {sorted(GUEST_TOOLS)}", a.out)
    rec = {"tools": got}
    if a.pin and os.path.exists(a.pin):
        p = rjson(a.pin)
        if not p or p.get("tools") != got:
            return fail(f"guest tool digests differ from the first boot's {a.pin}", a.out, rec)
    rec["ok"] = True
    wjson(a.out, rec, "x")
    if a.pin and not os.path.exists(a.pin):
        wjson(a.pin, rec, "x")
    print(f"GUEST TOOLS OK: {len(got)} digests {'equal to the first boot' if a.pin else ''}")
    return 0


def logcount(a):
    try:
        L = body(a.body)
    except OSError as e:
        return fail(f"log body: {e}", a.out)
    if not L or not L[0].startswith("Timestamp"):
        return fail("no compact log header: the collection is not proven", a.out)
    rx = re.compile(re.escape(a.pat), re.I if a.icase else 0)
    n = sum(bool(rx.search(x)) for x in L[1:])
    rec = {"pattern": a.pat, "icase": a.icase, "entries": len(L) - 1, "matches": n}
    if a.min is not None and n < a.min:
        return fail(f"{n} line(s) match {a.pat!r} (want >= {a.min})", a.out, rec)
    if a.max is not None and n > a.max:
        return fail(f"{n} line(s) match {a.pat!r} (want <= {a.max})", a.out, rec)
    rec["ok"] = True
    wjson(a.out, rec, "x")
    print(f"LOG OK: {n} of {len(L) - 1} entries match {a.pat!r}")
    return 0


def wsrep(a):
    try:
        L = body(a.body)
    except OSError as e:
        return fail(f"wsrep body: {e}", a.out)
    dirs, rc, reps = {}, {}, []
    for x in L:
        m = re.fullmatch(r"DIR (\S+) (present|absent)", x)
        if m:
            dirs[m.group(1)] = m.group(2)
            continue
        m = re.fullmatch(r"FINDRC (\S+) (\d+)", x)
        if m:
            rc[m.group(1)] = int(m.group(2))
            continue
        if x.startswith("/"):
            reps.append(x)
        else:
            return fail(f"an unexpected line {x[:120]!r}", a.out)
    rec = {"dirs": dirs, "find_rc": rc, "new_ws_reports": reps}
    sysd = "/Library/Logs/DiagnosticReports"
    if dirs.get(sysd) != "present":
        return fail(f"{sysd} was not collected ({dirs.get(sysd)})", a.out, rec)
    if len(dirs) != 2:
        return fail(f"{len(dirs)} report directories recorded (want the system and the user directory)", a.out, rec)
    for d, s in dirs.items():
        if s == "present" and rc.get(d) != 0:
            return fail(f"find in {d} failed (rc {rc.get(d)}): the collection is not zero reports", a.out, rec)
    if reps:
        return fail(f"{len(reps)} new WindowServer report(s) since boot: {reps[:3]}", a.out, rec)
    rec["ok"] = True
    wjson(a.out, rec, "x")
    print(f"WS REPORTS OK: 0 new since boot ({', '.join(f'{d} {s}' for d, s in dirs.items())})")
    return 0


def errclasses(a):
    try:
        L = body(a.body)
    except OSError as e:
        return fail(f"errlog body: {e}", a.out)
    if not L or not L[0].startswith("Timestamp"):
        return fail("no compact log header: the collection is not proven", a.out)
    cl = sorted({re.sub(r"\[[0-9]+:[0-9a-fx]+\]", "", re.sub(r"^[0-9-]+ [0-9:.+-]+ +[A-Za-z]+ +", "", x))
                 for x in L[1:]})
    rel = [c for c in cl if RELRE.search(c)]
    rec = {"lines": len(L) - 1, "classes": len(cl), "graphics_classes": rel,
           "other_classes": len(cl) - len(rel), "ok": True}
    wjson(a.out, rec, "x")
    print(f"ERROR/FAULT CLASSES: {len(L) - 1} lines, {len(cl)} classes, {len(rel)} of the graphics/display stack "
          f"(recorded, not judged)")
    return 0


def frame(a):
    ok, why = endpoint_bound(a.pid, a.ctl)
    rec = {"endpoint": why}
    if not ok:
        return fail(f"the frame endpoint is not the bound qdev-host's ({why})", a.out, rec)
    line, err = ctl_verb(a.ctl, "frame")
    rec["reply"] = line if line is not None else err
    if line is None:
        return fail(f"frame: {err}", a.out, rec)
    if re.fullmatch(r"ok \d+ off", line):
        rec["state"] = "off"
    elif re.fullmatch(r"ok \d+ \d+x\d+ stride \d+ format 0x[0-9a-f]{8}", line):
        rec["state"] = "on"
    else:
        return fail(f"frame reply {line!r} is neither 'ok <seq> off' nor an enabled scanout", a.out, rec)
    if rec["state"] != a.expect:
        return fail(f"frame state {rec['state']} (want {a.expect}): {line}", a.out, rec)
    rec["ok"] = True
    wjson(a.out, rec, "x")
    print(f"FRAME OK: {line} ({why})")
    return 0


def pngok(a):
    try:
        st = os.stat(a.file)
        with open(a.file, "rb") as f:
            head = f.read(8)
    except OSError as e:
        return fail(f"capture {a.file}: {e}")
    if not stat.S_ISREG(st.st_mode) or st.st_size <= 8 or head != b"\x89PNG\r\n\x1a\n":
        return fail(f"capture {a.file} is not a valid PNG ({st.st_size} bytes)")
    if st.st_mtime < a.since:
        return fail(f"capture {a.file} is older than this step ({st.st_mtime:.0f} < {a.since:.0f}): not fresh")
    print(f"CAPTURE OK: {a.file} {st.st_size} bytes, fresh")
    return 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("mode", choices=["arm", "ready", "score", "final", "tuple-pin", "tuple-check", "argv", "gid", "drv",
                                     "irqs", "tools", "logcount", "wsrep", "errclasses", "frame", "pngok"])
    for o in ("armdir", "arm", "seq", "watchunit", "watchinv", "serialunit", "serialinv", "ctl", "panelstop", "seqstop",
              "watchlog", "out", "ad", "vmid", "pin", "dropin", "pkg", "body", "build", "mac", "epoch-out", "gfx", "map",
              "pat", "expect", "file"):
        ap.add_argument("--" + o)
    for o in ("pid", "pstart", "qpid", "min", "max"):
        ap.add_argument("--" + o, type=int)
    ap.add_argument("--timeout", type=float, default=200.0)
    ap.add_argument("--since", type=float)
    ap.add_argument("--poll-s", type=float, default=POLL_S)
    ap.add_argument("--guest-every-s", type=float, default=GUEST_EVERY_S)
    ap.add_argument("--no-guest", action="store_true")
    ap.add_argument("--icase", action="store_true")
    ap.add_argument("--match-dir", action="append")
    ap.add_argument("--prev", action="append")
    a = ap.parse_args()
    if a.mode == "arm":
        a.watchdir = os.path.join(a.armdir, "intx-watch")
        a.marker = os.path.join(a.armdir, "INTX-WATCH.marker")
        return ArmMon(a).run()
    return {"ready": ready, "score": score, "final": final, "tuple-pin": tuple_pin, "tuple-check": tuple_check,
            "argv": argv_check, "gid": gid, "drv": drv, "irqs": irqs, "tools": tools, "logcount": logcount,
            "wsrep": wsrep, "errclasses": errclasses, "frame": frame, "pngok": pngok}[a.mode](a)


if __name__ == "__main__":
    sys.exit(main())
