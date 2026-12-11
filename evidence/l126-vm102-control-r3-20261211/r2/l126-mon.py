#!/usr/bin/python3 -I
"""l126-mon.py - lane L126 (2026-12-11): the run-owned, read-only phase monitor of the VM 102 stock-0xeeee INTx control.

Answers REWORK 20261211T090141Z findings 1-3 and 6 (live part).  It reads only: the 102-gpu0r qdev-host journal of one
bound PID, /proc/<pid>/stat of that PID, the 102-gpu0r control socket's read-only `stats` and `frame` verbs (the verbs
intx-watch already polls), the intx-watch unit state, output directory and marker, the controller latch, and the guest
log through the admitted controller `g` op (via the sequence's checked `ctl` dispatch).  It signals nothing, writes
only under --armdir, and never starts, stops or reconfigures anything.

Modes
  phase   --armdir D --arm A1|B1|A2|B2 --phase NAME --seconds S --pid P --pstart T --seq SEQ --since EPOCH
          [--match JSON ...]      follow one workload phase; exit 0 = phase complete, 4 = STOP (D/MON.STOP has why)
  argv    --dropin F --pkg DIR --pid P      the effective argv of P equals F's ExecStart with only the package dir
                                            replaced and the two display expansions empty (finding 5)
  score   --armdir D                        per-phase summaries -> D/score.json (C2a/C2c/C3 inputs)

Counter basis (finding 1).  Every `raise_irq #N: intx asserts=A reasserts=R held=H suppressed=S [mapper_reasserts=M]`
line of the bound PID is one sample; N is the plugin's raise counter (irq_count) at that raise, so N_last - N_first is
an exact raise delta between two samples (lines are logged for N <= 10 and every 60th raise).  At each sample the
monitor reads utime+stime of the same PID (clock ticks), so CPU and raises come from the same window and process
lifetime.  The INTx line generation comes from the `stats` poll (intx_line_gen); a generation change, a PID/start-time
change, fewer than two samples or dN < MIN_N make the phase UNSCORED, never a pass.
  C2a rate = dA/dN  (asserts already include the UNMASK re-asserts; reasserts are not added)
  C2c      = dR and dM reported separately, as decisions (M counts decisions made before a failed/deferred signal)
  C3       = d(utime+stime)/dN, process scope (the package, not B'' alone)
"""
import argparse, json, os, re, socket, subprocess, sys, threading, time

MIN_N = 600            # ten sampled intervals; below it a phase is unscored
ABS_RATE = 3.0         # C2a absolute limit (host assertion-counter rate)
REL_RATE = 1.5         # C2a relative limit against the matched A phase
POLL_S = 5.0
GUEST_EVERY_S = 30.0
GUEST_FAIL_MAX = 3
HB_MAX_AGE_S = 90.0    # intx-watch writes an hb line to watch.log every 60 s
CTL = "/run/qdev-host/102-gpu0r/control.sock"
WUNIT = "intx-watch-102"
LATCH = "/root/uvg/l126/PANEL.STOP"
RAISE_RE = re.compile(r"raise_irq #(\d+): intx asserts=(\d+) reasserts=(\d+) held=(\d+) suppressed=(\d+)"
                      r"(?: mapper_reasserts=(\d+))?")
ROUTE_RE = re.compile(r"irq: the client now triggers (\w+)")
TIMEOUT_PRED = "eventMessage CONTAINS \"Host command timeout\""


def now():
    return time.time()


def proc_cpu(pid):
    """(utime+stime ticks, starttime ticks) of pid, or None"""
    try:
        with open(f"/proc/{pid}/stat") as f:
            s = f.read()
    except OSError:
        return None
    rest = s[s.rindex(")") + 2:].split()
    return int(rest[11]) + int(rest[12]), int(rest[19])


def ctl_verb(verb):
    buf = b""
    try:
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
            s.settimeout(2.0)
            s.connect(CTL)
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


class Phase:
    def __init__(self, a):
        self.a = a
        self.d = a.armdir
        self.tag = a.phase
        self.samples = []          # (t, N, A, R, H, S, M|None, cpu, gen)
        self.routes = []
        self.gen = None
        self.gens = set()
        self.stop_why = None
        self.lock = threading.Lock()
        self.stopev = threading.Event()
        self.jproc = None
        self.raw = open(os.path.join(self.d, f"journal-raw-{self.tag}.txt"), "a", buffering=1)
        self.tsv = open(os.path.join(self.d, f"raise-{self.tag}.tsv"), "a", buffering=1)
        self.stv = open(os.path.join(self.d, f"stats-{self.tag}.tsv"), "a", buffering=1)
        self.log = open(os.path.join(self.d, "mon.log"), "a", buffering=1)
        self.match = []
        for m in a.match or []:
            try:
                with open(m) as f:
                    j = json.load(f)
                if j.get("scored"):
                    self.match.append((m, j["rate"]))
            except (OSError, ValueError, KeyError):
                pass

    def say(self, msg):
        self.log.write(f"{time.strftime('%FT%TZ', time.gmtime())} {self.a.arm} {self.tag}: {msg}\n")

    def stop(self, why):
        with self.lock:
            if self.stop_why is None:
                self.stop_why = why
        self.stopev.set()

    # ---------------------------------------------------------------- journal samples (one PID, live only)
    def journal(self):
        cmd = ["journalctl", "-f", "-n", "0", "-q", "-o", "cat", "_SYSTEMD_UNIT=qdev-host-device@102-gpu0r.service",
               f"_PID={self.a.pid}"]
        self.jproc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
        for line in self.jproc.stdout:
            if self.stopev.is_set():
                break
            t = now()
            m = RAISE_RE.search(line)
            r = ROUTE_RE.search(line)
            if not m and not r:
                continue
            self.raw.write(f"{t:.6f}\t{line.rstrip()}\n")
            if r:
                self.routes.append((t, r.group(1)))
                continue
            pc = proc_cpu(self.a.pid)
            if pc is None or pc[1] != self.a.pstart:
                self.stop("the bound qdev-host process changed or exited")
                break
            with self.lock:
                g = self.gen
            row = (t, int(m.group(1)), int(m.group(2)), int(m.group(3)), int(m.group(4)), int(m.group(5)),
                   int(m.group(6)) if m.group(6) is not None else None, pc[0], g)
            self.samples.append(row)
            self.tsv.write("\t".join("NA" if x is None else str(x) for x in row) + "\n")
            self.live_rate()

    def window(self):
        s = [x for x in self.samples]
        if len(s) < 2:
            return None, "fewer than two raise samples"
        if len({x[8] for x in s}) != 1 or s[0][8] is None:
            return None, "INTx line generation changed or unknown inside the phase"
        a, b = s[0], s[-1]
        dn = b[1] - a[1]
        if dn < MIN_N:
            return None, f"dN {dn} < {MIN_N}"
        w = {"dN": dn, "dA": b[2] - a[2], "dR": b[3] - a[3], "dH": b[4] - a[4], "dS": b[5] - a[5],
             "dM": (b[6] - a[6]) if (a[6] is not None and b[6] is not None) else None,
             "dcpu_ticks": b[7] - a[7], "t0": a[0], "t1": b[0], "gen": a[8]}
        w["rate"] = w["dA"] / dn
        w["cpu_per_raise_ticks"] = w["dcpu_ticks"] / dn
        return w, None

    def live_rate(self):
        w, _ = self.window()
        if not w:
            return
        if w["rate"] > ABS_RATE:
            self.stop(f"C2a absolute: dA/dN {w['rate']:.3f} > {ABS_RATE} (dN {w['dN']})")
        elif self.a.arm.startswith("B") and self.match:
            m, ra = self.match[0]
            if ra > 0 and w["rate"] > REL_RATE * ra:
                self.stop(f"C2a relative: dA/dN {w['rate']:.3f} > {REL_RATE} x matched {ra:.3f} ({m})")

    # ---------------------------------------------------------------- guest timeout probe (admitted controller g op)
    def guest_probe(self, since):
        cmd = (f"/usr/bin/log show --style compact --start \"$(/bin/date -r {int(since)} '+%Y-%m-%d %H:%M:%S')\" "
               f"--predicate '{TIMEOUT_PRED}' | /usr/bin/awk 'NR==1{{h=($0 ~ /^Timestamp/)}} /Host command timeout/{{n++}} "
               f"END{{print \"HDR=\" h+0 \" TIMEOUTS=\" n+0}}'")
        try:
            p = subprocess.run([self.a.seq, "ctl", "g", cmd], capture_output=True, text=True, timeout=25,
                               env=dict(os.environ, GT="20"))
        except subprocess.TimeoutExpired:
            return None
        m = re.search(r"HDR=(\d) TIMEOUTS=(\d+)", p.stdout)
        if p.returncode != 0 or not m or m.group(1) != "1":
            return None
        return int(m.group(2))

    def run(self):
        a = self.a
        line, err = ctl_verb("stats")         # the line generation is known before the first raise sample
        if line is None:
            self.stop(f"stats unavailable at phase start {err}: live stop rules not observable")
        else:
            self.gen = kv(line).get("intx_line_gen")
            self.gens.add(self.gen)
        threading.Thread(target=self.journal, daemon=True).start()
        t_end = now() + a.seconds
        next_g = now() + GUEST_EVERY_S
        gfail = 0
        g_since = a.since
        self.say(f"start pid={a.pid} pstart={a.pstart} seconds={a.seconds} match={self.match}")
        while not self.stopev.is_set() and now() < t_end:
            pc = proc_cpu(a.pid)
            if pc is None or pc[1] != a.pstart:
                self.stop("the bound qdev-host process changed or exited")
                break
            line, err = ctl_verb("stats")
            fr, ferr = ctl_verb("frame")
            if line is None:
                self.stop(f"stats unavailable {err}: live stop rules not observable")
                break
            k = kv(line)
            g = k.get("intx_line_gen")
            with self.lock:
                self.gen = g
            self.gens.add(g)
            self.stv.write(f"{now():.3f}\t{line}\t{fr if fr else ferr}\n")
            if k.get("intx_trigger_index") != "intx":
                self.stop(f"route is {k.get('intx_trigger_index')}, not intx (C1)")
            elif k.get("intx_fail_total", "0") != "0":
                self.stop(f"intx_fail_total={k.get('intx_fail_total')} (C2a)")
            if os.path.exists(a.marker):
                self.stop(f"intx-watch fired: {open(a.marker).read().strip()[:300]}")
            st = subprocess.run(["systemctl", "is-active", WUNIT], capture_output=True, text=True).stdout.strip()
            if st != "active":
                self.stop(f"intx-watch unit is {st}: coverage missing")
            try:
                age = now() - os.path.getmtime(os.path.join(a.watchdir, "watch.log"))
                if age > HB_MAX_AGE_S:
                    self.stop(f"intx-watch silent for {age:.0f} s: coverage missing")
            except OSError:
                self.stop("intx-watch watch.log missing: coverage missing")
            if os.path.exists(LATCH):
                self.stop("PANEL.STOP exists")
            if now() >= next_g:
                next_g = now() + GUEST_EVERY_S
                n = self.guest_probe(g_since - 5)
                if n is None:
                    gfail += 1
                    self.say(f"guest probe failed ({gfail}/{GUEST_FAIL_MAX})")
                    if gfail >= GUEST_FAIL_MAX:
                        self.stop(f"{GUEST_FAIL_MAX} consecutive guest probes failed")
                else:
                    gfail = 0
                    if n > 0:
                        self.stop(f"guest logged Host command timeout ({n})")
            self.stopev.wait(POLL_S)
        self.stopev.set()
        if self.jproc and self.jproc.poll() is None:
            self.jproc.terminate()
            try:
                self.jproc.wait(5)
            except subprocess.TimeoutExpired:
                self.jproc.kill()
        w, why = self.window()
        out = {"arm": a.arm, "phase": self.tag, "pid": a.pid, "pstart": a.pstart, "samples": len(self.samples),
               "routes": self.routes, "gens": sorted(x for x in self.gens if x is not None), "scored": w is not None,
               "unscored_why": why, "stop": self.stop_why}
        if w:
            out.update(w)
            if a.phase.startswith("burst") and w["dN"] < 1000:
                out["exposure"] = f"MEASUREMENT_HARNESS: burst dN {w['dN']} < 1000"
        elif a.phase.startswith("burst"):
            out["exposure"] = f"MEASUREMENT_HARNESS: burst unscored ({why})"
        with open(os.path.join(self.d, f"mon-{self.tag}.json"), "w") as f:
            json.dump(out, f, indent=1)
        if self.stop_why:
            with open(os.path.join(self.d, "MON.STOP"), "a") as f:
                f.write(f"{time.strftime('%FT%TZ', time.gmtime())} {a.arm} {self.tag}: {self.stop_why}\n")
            self.say(f"STOP {self.stop_why}")
            return 4
        self.say(f"done scored={out['scored']} {why or ''}")
        return 0


def argv_check(a):
    """finding 5: the effective argv of the live process = the 62 ExecStart, package dir replaced, expansions empty"""
    import shlex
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


def score(a):
    rows = {}
    for fn in sorted(os.listdir(a.armdir)):
        if fn.startswith("mon-") and fn.endswith(".json"):
            with open(os.path.join(a.armdir, fn)) as f:
                j = json.load(f)
            rows[j["phase"]] = j
    tot = {"dN": 0, "dA": 0, "dR": 0, "dcpu_ticks": 0, "dM": 0}
    hasm = True
    for j in rows.values():
        if j.get("scored"):
            for k in ("dN", "dA", "dR", "dcpu_ticks"):
                tot[k] += j[k]
            if j.get("dM") is None:
                hasm = False
            else:
                tot["dM"] += j["dM"]
    if not hasm:
        tot["dM"] = None
    out = {"phases": rows, "pooled_scored": tot}
    with open(os.path.join(a.armdir, "score.json"), "w") as f:
        json.dump(out, f, indent=1)
    print(json.dumps(tot))
    return 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("mode", choices=["phase", "argv", "score"])
    ap.add_argument("--armdir")
    ap.add_argument("--arm")
    ap.add_argument("--phase")
    ap.add_argument("--seconds", type=float)
    ap.add_argument("--pid", type=int)
    ap.add_argument("--pstart", type=int)
    ap.add_argument("--seq")
    ap.add_argument("--since", type=float)
    ap.add_argument("--match", action="append")
    ap.add_argument("--dropin")
    ap.add_argument("--pkg")
    a = ap.parse_args()
    if a.mode == "argv":
        return argv_check(a)
    if a.mode == "score":
        return score(a)
    a.watchdir = os.path.join(a.armdir, "intx-watch")
    a.marker = os.path.join(a.armdir, "INTX-WATCH.marker")
    return Phase(a).run()


if __name__ == "__main__":
    sys.exit(main())
