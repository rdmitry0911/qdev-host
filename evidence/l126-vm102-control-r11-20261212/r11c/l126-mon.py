#!/usr/bin/python3 -I
"""l126-mon.py R11 - lane L126 (2026-12-11): the run-owned, read-only monitor and record parsers of the VM 102 stock-0xeeee
INTx control.
R11 (C4, the R10 window's arm A1 STOP 23:18:45Z, MEASUREMENT_HARNESS; R9 text below kept): `logcount --self-pred P`
  drops exactly the `log` tool's own invocation record of the query sent with predicate P - the shape of the real
  record (R10 A1 g/tboot.body): a Df line of process `log[PID:TID]`, subsystem `[com.apple.log:]`, message
  `log run noninteractively, parent: ..., args: ...` whose args hold `'--predicate' 'P'`.  Every other line counts,
  any other process-log line and a self record without that predicate argument included.  The dropped count is
  recorded (self_records); entries excludes it.  Independent of whether macOS's predicate excludes the record.
R9 answers REWORK AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261211T202703Z (narrow; R8 text below kept):
  F1  the live latch evaluates a closed phase's ABSOLUTE rule at its first valid bracketing poll, never behind the
      display wait; only the relative comparison (B arms) waits up to 30 s for the end display read; at MON.END a
      relative comparison whose display is still unresolved is recorded unscored (monitor_end.relative_unscored).
  F2  `dset --lock`: the lock witness is the sequence's lockstate() record (L117's lockparse/lockstate, copied
      byte-identically: a recursive-descent awk parse where crossed delimiters are parse=bad, the user compared on the
      exact quoted value of the ONE on-console session, exactly one root "IOConsoleLocked" = Yes|No line; unlocked only
      if that session's key is No or absent AND IOConsoleLocked is No); `dset` takes its decision field screen_locked
      and passes only "no"; a malformed record or anything else is unknown (a STOP).  It also records loginwindow's
      autoLoginUserScreenLocked (rc and value) as an observation, not a gate.
  F3  `score` records the sleep/wake receipts the sequence writes (sleep<c>-frame.json, sleep<c>-edge.json,
      wake<c>-pre-frame.json, wake<c>-edge.json) per cycle; a missing or failed receipt is unresolved (no full credit).
R7 answers REWORK AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261211T174006Z (the monitor side of findings 1-2):
  F1  `score` records the sequence's checked watcher cleanup disposition (watch-stop.txt, last line) and gives no
      part-1 credit unless it is DISARMED; `final` reads it again per arm and withholds C3 for any other disposition.
  F2  `pending` refuses an obligation entry that names no restart ID (prior obligation UNKNOWN, restart UNATTRIBUTED,
      UNJOINED controller call) in EITHER handoff, whatever other restart IDs the same line names.
  W   (display branch, L117 R5l discriminator 174200Z: a caffeinate -u wake observed) `frame --expect any` records the
      bound endpoint's display state at each phase mark; the live journal follower records the bound qdev-host's
      display_sleep transitions (display.tsv); `score` keeps both per phase; `final` admits a phase to C3 only with a
      steady display (begin = end, no transition inside) of the same state in all four arms (others: display_excluded).
R8 (addendum to ALLOW 185927Z; the lock-screen and 30 s re-sleep facts of L117 R5m A1):
  (a) `dedge`: the journal display edge after a sleep/wake call (sleep and wake evidence; no image comparison).
  (b) `dset`: the owner's guest settings at each arm's boot (displaysleep 0, idleTime 0, the console session unlocked).
  (c) C2a's relative rule (score and the live latch) only for a steady display, against an A phase with the same
      steady state; otherwise the comparison is unscored.
  (d) `disp_edge`: a repeated asleep message (", already asleep") is no edge.
  An unreadable or malformed display.tsv is unresolved display coverage (None), not an empty edge list.
R6 answers REWORK AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261211T163246Z finding 4 (and the parser side of 3):
  F3  `pending` reads the pre-stop boots in both forms (bootuuid=X; the JSON field "bootuuid": "X").
  F4  `pending` compares the prior boot identities across both handoffs (part of the agreed decision); `bootpass`
      binds the console record, the disk-log window (boot epoch .. that record's guest clock) and the boot-wide C4
      record to the authenticated boot (--id guest-id.json; id_sha in the line) and refuses an A1 boot equal to an
      inherited pre-stop boot; `logcount --gnow --idrec` requires the query's own BOOT/BOOTUUID read to be that boot.
R5 answers REWORK AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261211T123856Z:
  F1  (simplified) no live guest probe: C4 is credited from the sequence's boot-wide queries only; the monitor's one
      child (its journal follower) stays in the monitor's session, which the sequence starts with setsid and reaps by
      session id after the monitor ended or was killed.
  F3  `final` intersects only C3-eligible phases (valid AND burst exposure ok) across the four arms.
  F4  `tuple-pin --against` re-resolves the writable tuple before every arm restart and compares it with S0's pins;
      `--rc-pin PATH=SHA` pins VM 102's post-change readconfig contents (coordinator 15:19Z).
  F5  `disklog` qualifies every class positively (the reviewed VM 102 class list from L117's real A1/B1 bodies; the
      APFS unclean-unmount reload class only with --hardstop yes, i.e. the boot follows a joined hard stop); an
      unreviewed class keeps the obligation pending.  `pending` also returns the prior boot identities.  `bootpass`
      writes the ONE-line boot-check terminal bound to the boot, the complete join (RID-bound terminal, call epoch)
      and the records; the hard-stop admission must match the joined restart (A1: the prior obligation).
  F6  `logcount --gnow` requires the cutoff after the authenticated boot epoch and any prior cutoff, and a complete
      read (the captured stderr has no partial-read warning).
R4 answered REWORK 110108Z:
  F1  MON.END is acknowledged only after a final host and serial observation and the closed-phase scoring.
  F2  a closed phase is scored live when its bracketing poll arrives; a confirmed C2a violation (absolute or relative) is
      a latched STOP; `score` returns 4 on any violation (the backstop) and records unscored/thin items outside part-1
      acceptance; `final` counts C3 only over arms with a completion record and no latch.
  F4  configured disks resolved by full path (pvesm path) against the command line's PVE drive id/node-name (-drive or
      -blockdev JSON); every disk a -readconfig stanza introduces bound; every writable input inside VM 102's scope C;
      the hook chain pinned; `drv` requires loaded records with both UUIDs; `irqs` requires the filed F5 route (<0x25 1>
      shared by gfx and iosurface-mapper); readiness requires the expected host INTID.
  F5  `gstate` (console witness, guest clock, boot identity) and `disklog` (boot-scoped kernel disk log) parsers, ported
      from L117 R5e iso-gstate; `logcount --gnow` records the credited cutoff of a boot-wide query.
It signals only its own child (its journalctl follower), writes only under the arm
directory or the given --out, and never starts, stops or reconfigures a unit, a VM or a file outside them.

Modes
  arm        the arm-long monitor, from the watcher's readiness record through collection (finding 2): host checks every
             --poll-s (bound qdev-host PID/start, bound QEMU cmdline, the control endpoint held by the bound PID, stats
             with every required token, the owned watcher and serial invocations, trigger.txt/TRIGGERED/marker, both
             latches, the live journal follower).  A STOP is written to ARMDIR/MON.STOP at once (the sequence polls it every second); exit 4.  ARMDIR/MON.END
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
HB_MAX_AGE_S = 90.0         # intx-watch writes a heartbeat line every 60 s
ENDPOINT_EVERY = 12         # polls between two control-endpoint ownership checks (the first poll included)
HASH_MAX = 512 << 20        # immutable inputs up to this size are content-hashed; larger ones keep a stat identity
UNIT102 = "qdev-host-device@102-gpu0r.service"
RAISE_RE = re.compile(r"raise_irq #(\d+): intx asserts=(\d+) reasserts=(\d+) held=(\d+) suppressed=(\d+)"
                      r"(?: mapper_reasserts=(\d+))?")
ROUTE_RE = re.compile(r"irq: the client now triggers (\w+)")
# R7 (W): the bound qdev-host's display-sleep transitions (plugins/uniq-vgpu/uniq-vgpu.c pvg_log, present at both
# ea1ad23 (A) and 3188f8e (B); seen in L117 R5l's B1 journal for the A package)
DISP_RE = re.compile(r"\[uniq-vgpu-ml\] display_sleep: display 0 (asleep|awake) ")


def disp_edge(line):
    """R8 (d): 'off' / 'on' for a real display-sleep edge in a plugin display_sleep line, else None.  The plugin logs
    the asleep line on every sleep message, with ", already asleep" when the display was asleep already
    (uniq-vgpu.c pvg_display_sleep, ea1ad23/3188f8e): that repeat is no edge.  An awake line is logged only on a change."""
    m = DISP_RE.search(line)
    if not m or (m.group(1) == "asleep" and ", already asleep)" in line):
        return None
    return "off" if m.group(1) == "asleep" else "on"


def load_dt(d):
    """R8: the live follower's display edges [(t, 'on'|'off')] from display.tsv; None when the file is unreadable or
    malformed (unresolved display coverage, not an empty edge list: ruling 185927Z condition 4)"""
    try:
        with open(os.path.join(d, "display.tsv")) as f:
            rows = [x.rstrip("\n").split("\t") for x in f if x.strip()]
        out = [(float(t), s) for t, s in rows]
    except (OSError, ValueError):
        return None
    return out if all(s in ("on", "off") for _, s in out) else None


def dsteady(v):
    """R8 (c): the steady display state of a phase record ('on' / 'off': both marks read and equal, no edge inside the
    phase), else None"""
    v = v or {}
    b = v.get("begin")
    return b if b in ("on", "off") and v.get("end") == b and v.get("transitions") == [] else None
STATS_REQ = ("irqs", "intx_trigger_index", "intx_line_gen", "intx_fail_total", "listeners")   # R11 (H8): + listeners
START_RE = re.compile(r"^\S+ start vm=(\S+) qemu_pid=(\S+) qdev_host_pid=(\S+) unit=(\S+) intid=(\S+) \(([^)]*)\)")
HB_RE = re.compile(r"^\S+ hb irqs=(\S+) dropped=(\S+) intx_fail_total=(\S+) intx_fail_open=(\S+) vgic=(\S+) "
                   r".* journal_lines=(\S+) guest=")
PANIC_RE = re.compile(rb"panic\(cpu \d+ caller|Debugger called: <panic>|Kernel panic")
UUID_RE = re.compile(r"[0-9A-Fa-f]{8}-(?:[0-9A-Fa-f]{4}-){3}[0-9A-Fa-f]{12}")
STOCK_BUNDLES = ("com.apple.driver.AppleParavirtGPUIOGPUFamily", "com.apple.iokit.AppleParavirtIOSurface")
BRIDGE_RE = re.compile(r"uniq-?vgpu|virgl", re.I)
GL_BUNDLE = "dev.uniqvgpu.armgl"      # R11 (H2): VM 102's GL transport kext (ESP config "UniqVGPUArmGL.kext", Enabled)
# R11 (coordinator 2026-12-12, live ESP read 1225204c: /EFI/OC/Kexts/VmmHideAnisette.kext/Contents/Info.plist 150714f4,
# Kernel>Add Enabled): the anisette-hiding kext, not a GPU or interrupt consumer; its id contains "virgl", so its exact
# record (this id, this version) is recorded, not gated; P0 pins its UUID
ANI_BUNDLE, ANI_VERSION = "org.applevirgl.VmmHideAnisette", "0.1.0"
RELRE = re.compile(r"uniq-?vgpu|qdev|IOAccel|IOGPU|IOAF|Metal|AGX|AppleParavirt|WindowServer|SkyLight|CoreDisplay|"
                   r"QuartzCore|CoreAnimation|IOMFB|IOMobileFramebuffer|AppleDisplay|DisplayServices", re.I)
GUEST_TOOLS = ("/usr/bin/osascript", "/usr/bin/pmset", "/usr/bin/caffeinate", "/usr/bin/log", "/bin/date",
               "/usr/bin/find", "/usr/bin/grep", "/usr/sbin/ioreg", "/usr/bin/kmutil", "/usr/sbin/sysctl",
               "/sbin/ifconfig", "/usr/bin/sw_vers", "/usr/bin/true",
               # R4 F5: the producers of the console witness read (gstate)
               "/usr/bin/stat", "/usr/sbin/scutil", "/usr/bin/pgrep", "/usr/bin/who", "/usr/bin/sed", "/usr/bin/awk",
               "/usr/bin/wc", "/usr/bin/tr",
               # R5 F1: the in-guest alarm that bounds the Finder burst (perl's alarm survives its exec of osascript)
               "/usr/bin/perl",
               # R11 (consultation H11): G_DSET's readers and the digest tool itself
               "/usr/bin/defaults", "/usr/bin/head", "/usr/bin/cut", "/usr/bin/shasum")
# R4 (finding 4): the filed F5 tuple (request 084651Z section 2): gfx and iosurface-mapper share INTID 0x25 at level
# (DT flags 1 = level, qdev-host pvg_intx_xnu_model_test.c:27); the host INTID the watcher must enable is the same 37
INTID_EXP = 37
F5_ROUTE = ((0x25, 1),)
# kmutil showloaded --list-only: Index Refs Address Size Wired Name (Version) UUID <Linked Against>
KMUTIL_RE = re.compile(r"^\s*\d+\s+\d+\s+(?:0x[0-9a-fA-F]+|0)\s+(?:0x[0-9a-fA-F]+|0)\s+(?:0x[0-9a-fA-F]+|0)\s+(\S+)\s+"
                       r"\(([^)]*)\)\s+([0-9A-Fa-f]{8}-(?:[0-9A-Fa-f]{4}-){3}[0-9A-Fa-f]{12})\s+<[^>]*>\s*$")
SKEW_S = 60                 # guest clock vs host clock (L117 R5d SKEW_S)
CONF_VM_DISKS = ("efidisk", "virtio", "scsi", "sata", "ide", "tpmstate")
RC_SECTIONS_OK = {"device"}                       # -readconfig stanzas reviewed as introducing no storage
RC_MEM_OK = {"memory-backend-memfd", "memory-backend-ram"}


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


def platch(path, reason):
    """R11 REWORK F1: the durable panel STOP latch in the controller's form (l125-stand.sh latch(): one "<UTC> <reason>"
    line, appended when the latch exists): the line fsynced, then its directory"""
    if not path:
        raise OSError("no --panelstop path")
    dwrite(path, f"{iso()} {reason}\n", "a")
    fd = os.open(os.path.dirname(os.path.abspath(path)), os.O_RDONLY)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)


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


def select_match(phase, dirs, disp="any"):
    """the first usable positive matched rate, in the given order; else an explicitly unscored comparison.  R8 (c):
    `disp` is the B phase's steady display state ('on'/'off'); an A phase counts only with the same steady state;
    None (the B phase is not steady) leaves the comparison unscored"""
    why = []
    if disp is None:
        return {"arm": None, "rate": None, "unscored": "the phase's display is not steady (R8: no relative match)"}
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
        elif disp != "any" and dsteady(j.get("display")) != disp:
            why.append(f"{arm}: display {dsteady(j.get('display'))} (steady state, None = not steady), not the "
                       f"phase's steady {disp}")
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
        self.disp = []                      # R8: the display edges seen live (t, 'on'|'off')
        self.jproc = None
        self.ending = threading.Event()     # MON.END seen
        self.closed = {}                    # phase -> the live closed-phase result (finding 2)
        self.matches = {}
        self.ser_off = 0
        self.ser_tail = b""
        op = lambda n: open(os.path.join(self.d, n), "a", buffering=1)
        self.f_s, self.f_p, self.f_j = op("samples.tsv"), op("polls.tsv"), op("jevents.tsv")
        self.logf, self.raw = op("mon.log"), op("journal-raw.txt")
        self.f_d = op("display.tsv")        # R7 (W): display-sleep transitions of the bound qdev-host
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
            dm = None if m else DISP_RE.search(line)
            if not m and not dm and not ROUTE_RE.search(line):
                continue
            self.raw.write(f"{t:.6f}\t{line.rstrip()}\n")
            de = disp_edge(line) if dm else None
            if de:      # R7 (W) / R8 (d): a real display-sleep edge only, for the per-phase display state
                self.f_d.write(f"{t:.6f}\t{de}\n")
                with self.lock:
                    self.disp.append((t, de))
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

    # R5 (ruling 123856Z finding 1, simplified): no live guest probe.  C4 is credited only from the sequence's two
    # boot-wide queries (from the authenticated boot epoch, before workload and at the credited cutoff); the monitor
    # has one child, its journal follower, in the monitor's own session, which the sequence reaps by session id.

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
        # R11 REWORK 031607Z: the viewer field of ANY reply from the bound endpoint (also one that fails the C1/C2a
        # rules or the stats validation below) is taken before every host-error return: a viewer is a panel positive
        viewer = k.get("listeners") not in (None, "0")
        host = None     # the host error this same reply carries (C1, C2a, unusable stats), kept in the STOP reason
        if line is not None:
            miss = [x for x in STATS_REQ if x not in k]
            bad = [x for x in ("irqs", "intx_line_gen", "intx_fail_total") if x in k and not k[x].isdigit()]
            if miss or bad:
                line, err = None, f"[stats lacks {miss}, malformed {bad}]"
        if line is None:
            with self.lock:
                self.polls.append((t, False, None, None, None, None))
            self.f_p.write(f"{t:.6f}\t0\tNA\tNA\tNA\tNA\t{err}\n")
            host = f"stats unavailable {err}: the live stop rules and the window generation are not observable"
        else:
            with self.lock:
                self.polls.append((t, True, k["intx_line_gen"], k["intx_trigger_index"], k["intx_fail_total"],
                                   int(k["irqs"])))
            self.f_p.write(f"{t:.6f}\t1\t{k['intx_line_gen']}\t{k['intx_trigger_index']}\t{k['intx_fail_total']}\t"
                           f"{k['irqs']}\t{line}\n")
            if k["intx_trigger_index"] != "intx":
                host = f"route is {k['intx_trigger_index']}, not intx (C1)"
            elif k["intx_fail_total"] != "0":
                host = f"intx_fail_total={k['intx_fail_total']} (C2a)"
        # R11 (consultation H8): the viewer-absence condition held live: no Display1 listener at any poll after
        # readiness (listeners = the plugin's Display1 listener list; controller screendumps are not listeners)
        # R11 REWORK 020817Z F1: a live viewer is a panel positive (condition 3): the durable panel STOP latch
        # ($K/PANEL.STOP, the controller's LATCH, in its "<UTC> <reason>" line form) is written FIRST, then MON.STOP:
        # the sequence's exit refuses on PANEL.STOP and the controller refuses every mutating op (no ghalt, no
        # controller stop, no release); recovery is the coordinator's.  Every other monitor STOP keeps the ordinary exit.
        # R11 REWORK 031607Z: this takes precedence over the same reply's host error, which the reason keeps; the
        # MON.STOP reason starts with the viewer text the sequence's fallback guard reads
        if viewer:
            why = f"listeners={k['listeners']}: a Display1 viewer is attached (ruling condition 3)"
            if host:
                why += f"; the same reply also: {host}"
            try:
                platch(self.a.panelstop, f"L126 arm {self.a.arm} monitor: {why}; the claim stays held for coordinator recovery")
            except OSError as e:
                why += f" (the PANEL.STOP write FAILED: {e})"
            return self.stop(why)
        if host:
            return self.stop(host)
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

    def live_disp(self, name, b, e, t):
        """R8 (c): the phase's steady display state so far (an open phase: its begin read and no edge since), or None"""
        v = {k: (rjson(os.path.join(self.d, f"disp-{name}-{k}.json")) or {}).get("state") for k in ("begin", "end")}
        if e is None:
            v["end"] = v["begin"]
        with self.lock:
            v["transitions"] = [f"{x:.3f} {s}" for x, s in self.disp if b < x < (t if e is None else e)]
        return dsteady(v)

    def violation(self, name, w, when, disp=None, rules="ar"):
        """a confirmed C2a violation on a valid window, or None.  R8 (c): the relative rule only for a steady display
        matched to an A phase with the same steady state.  R9 F1: `rules` = "a" (absolute), "r" (relative) or both"""
        if "a" in rules and w["rate"] > ABS_RATE:
            return f"C2a absolute ({when}): {name} dA/dN {w['rate']:.3f} > {ABS_RATE} (dN {w['dN']})"
        if "r" in rules and self.a.arm.startswith("B"):
            m = self.matches.get((name, disp))
            if m is None:
                m = self.matches[(name, disp)] = select_match(name, self.a.match_dir, disp)
                self.say(f"{name}: relative match (display {disp}) {m}")
            if m["arm"] and w["rate"] > REL_RATE * m["rate"]:
                return (f"C2a relative ({when}): {name} dA/dN {w['rate']:.3f} > {REL_RATE} x {m['arm']} "
                        f"{m['rate']:.3f}")
        return None

    def live_check(self, t, final=False):
        """R4 F2: the open phase live (staleness-gated), and every CLOSED phase once its bracketing poll has arrived:
        a closing phase's first valid result can be a storm; a confirmed violation is a latched STOP.  R9 F1 (ruling
        202703Z finding 1): the absolute rule at that first valid bracketing poll, never behind the display wait; only
        the relative comparison (B arms) waits up to 30 s for the end display read; `final` (MON.END) resolves every
        pending comparison now (an unresolved display leaves it unscored)"""
        with self.lock:
            s, p, j = list(self.samples), list(self.polls), list(self.jlost)
        for name, b, e in read_phases(self.d):
            if e is None:
                w, _ = window(s, p, b, t, j, live=True, now_t=t)
                v = self.violation(name, w, "open phase", self.live_disp(name, b, None, t)) if w else None
                if v:
                    return self.stop(v)
                continue
            c = self.closed.get(name)
            if c is not None and not c.get("rel_pending"):
                continue
            w, why = window(s, p, b, e, j)
            if c is None:
                if w is None and why.startswith("no stats poll at or after"):
                    continue                   # not bracketed yet: scored when the next poll arrives
                c = self.closed[name] = {"valid": w is not None, "why": why, "rate": w["rate"] if w else None,
                                         "dN": w["dN"] if w else None, "scored_at": t}
                self.say(f"{name} closed: " + (f"dA/dN {w['rate']:.3f} dN {w['dN']}" if w else f"not scored ({why})"))
                # R9 F1: the absolute rule now, at the first valid bracketing poll, whatever the display read's state
                v = self.violation(name, w, "closed phase, at its bracketing poll", rules="a") if w else None
                if v:
                    c["violation"] = v
                    return self.stop(v)
                if not (w and self.a.arm.startswith("B")):
                    continue                   # no relative rule (an A arm, or no valid window)
                c["rel_pending"] = True
            # R8 (c): the relative comparison needs the end display read, due right after the end mark (R9 F1: only
            # this comparison waits; at MON.END it is resolved now, unscored if the display is still unresolved)
            if not final and not os.path.exists(os.path.join(self.d, f"disp-{name}-end.json")) and t - e < 30:
                continue
            del c["rel_pending"]
            disp = self.live_disp(name, b, e, t)
            c["rel_display"] = disp or "unresolved or not steady: the relative comparison is unscored"
            v = self.violation(name, w, "closed phase, at its bracketing poll", disp, rules="r") if w else None
            if v:
                c["violation"] = v
                return self.stop(v)

    def run(self):
        a = self.a
        threading.Thread(target=self.journal, daemon=True).start()
        t0 = now()
        while self.jproc is None and not self.stopev.is_set() and now() - t0 < 10:
            time.sleep(0.05)
        if self.jproc is None and not self.stopev.is_set():
            self.stop("the journal follower did not start within 10 s")
        self.say(f"start pid={a.pid} pstart={a.pstart} qpid={a.qpid} watch={a.watchunit}/{a.watchinv} "
                 f"serial={a.serialunit or 'none'} match={a.match_dir}")
        i, ended, fin = 0, False, {}
        while not self.stopev.is_set():
            if os.path.exists(os.path.join(self.d, "MON.END")):
                ended = True
                break
            self.poll_once(i)
            if i == 0 and not self.stopev.is_set():
                dwrite(os.path.join(self.d, "mon.ready"), f"{iso()} first poll complete\n", "x")
            i += 1
            self.stopev.wait(a.poll_s)
        if ended:
            # MON.END is acknowledged only after a final host + serial observation (the endpoint check included; it
            # is also the bracketing poll of the last phase) and the closed-phase scoring of every phase
            self.ending.set()
            fin["mon_end_seen"] = iso()
            if not self.stopev.is_set():
                self.poll_once(0)
                fin["final_poll"] = "STOP" if self.stopev.is_set() else f"ok at {iso()}"
            if not self.stopev.is_set():
                self.live_check(now(), final=True)
                fin["closed_phases"] = self.closed
                pend = [n for n, b, e in read_phases(self.d) if e is not None and n not in self.closed]
                fin["closed_not_scored"] = pend
                # R9 F1: relative comparisons whose display was unresolved at MON.END (unscored, not passed)
                fin["relative_unscored"] = sorted(n for n, c in self.closed.items()
                                                  if str(c.get("rel_display", "")).startswith("unresolved"))
                op = [n for n, b, e in read_phases(self.d) if e is None]
                if op:
                    self.stop(f"MON.END with phase(s) {op} still open")
        self.ending.set()
        self.stopev.set()
        if self.jproc is not None and self.jproc.poll() is None:
            try:
                self.jproc.terminate()
                self.jproc.wait(5)
            except (OSError, subprocess.TimeoutExpired):
                self.jproc.kill()
            self.f_j.write(f"{now():.6f}\tend\t{'MON.END' if ended else 'STOP'}\n")
        wjson(os.path.join(self.d, "mon-arm.json"),
              {"arm": a.arm, "pid": a.pid, "pstart": a.pstart, "qpid": a.qpid, "samples": len(self.samples),
               "polls": len(self.polls), "stop": self.stop_why, "end": fin, "ended": iso()})
        self.say(f"end stop={self.stop_why}")
        return 4 if self.stop_why else 0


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
                    if int(intid) != a.intid:      # R4 F4: the expected enabled host INTID of the filed F5 route
                        return fail(f"the watcher derived INTID {intid}, not the filed F5 route's {a.intid}: {ln}", a.out)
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
                rec = {"ok": True, "start": start, "hb": ln, "vgic": vg, "qpid": a.qpid, "pid": a.pid,
                       "intid_expected": a.intid}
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


# R7 F1: the sequence's checked watcher cleanup disposition (l126-seq.sh wrec): the LAST line of ARMDIR/watch-stop.txt;
# only DISARMED permits arm credit (a missing or malformed record is NONE)
WSTOP_RE = re.compile(r"\S+ watcher \d+: DISPOSITION=(DISARMED|FIRED_TERMINAL|FIRED_PARTIAL|UNCONFIRMED|ENDED) .*")


def wcleanup(d):
    t = readfirst(os.path.join(d, "watch-stop.txt"))
    last = t.splitlines()[-1] if t else None
    m = WSTOP_RE.fullmatch(last) if last else None
    return {"disposition": m.group(1) if m else "NONE", "line": last}


def rjson(path):
    try:
        with open(path) as f:
            return json.load(f)
    except (OSError, ValueError):
        return None


# R9 F3 (ruling 202703Z finding 3): the sleep/wake receipts the sequence writes per cycle (l126-seq.sh, R8 (a)): the
# endpoint OFF and the journal asleep edge after the sleep call, the endpoint ON and the journal awake edge after the
# wake call; each must be present with ok true and its state, else the cycle is unresolved
SW_RECEIPTS = (("sleep_frame", "sleep{c}-frame.json", "state", "off"), ("sleep_edge", "sleep{c}-edge.json", "want", "off"),
               ("wake_frame", "wake{c}-pre-frame.json", "state", "on"), ("wake_edge", "wake{c}-edge.json", "want", "on"))


def wcycle(d, c):
    r = {"wake_marker": os.path.exists(os.path.join(d, f"wake{c}.ok")),
         "round_trip": readfirst(os.path.join(d, f"wake{c}-rt.txt")),
         "ws_reports": rjson(os.path.join(d, f"wake{c}-wsrep.json"))}
    un = []
    for k, f, field, want in SW_RECEIPTS:
        f = f.format(c=c)
        j = rjson(os.path.join(d, f))
        r[k] = {"file": f, "receipt": j}
        if not (isinstance(j, dict) and j.get("ok") is True and j.get(field) == want):
            un.append(f"{f}: " + ("missing or unreadable" if j is None else
                                  f"not ok with {field} {want} (ok {j.get('ok')!r}, {field} {j.get(field)!r})"
                                  if isinstance(j, dict) else "not a record"))
    if not r["wake_marker"]:
        un.append(f"wake{c}.ok: missing (the cycle did not complete)")
    r["unresolved"] = un
    r["ok"] = not un
    return r


def score(a):
    d = a.armdir
    S, P, J = load_samples(d), load_polls(d), load_jlost(d)
    DT = load_dt(d)     # R7 (W); R8: None = unreadable or malformed (unresolved), not an empty edge list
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
        # R7 (W): the bound endpoint's display state at the phase's begin and end marks (frame --expect any records)
        # and the display-sleep edges the live journal follower saw inside the phase (display.tsv; R8 (d): real edges
        # only).  R8: computed before the relative rule, which now needs it
        j["display"] = {k: (rjson(os.path.join(d, f"disp-{name}-{k}.json")) or {}).get("state") for k in ("begin", "end")}
        j["display"]["transitions"] = (None if e is None or DT is None else
                                       [f"{t:.3f} {s}" for t, s in DT if b < t < e])
        if a.arm.startswith("B"):
            # R8 (c): the relative rule only for a steady display, against an A phase with the same steady state
            m = select_match(name, a.match_dir, dsteady(j["display"]))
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
        "c4": {"boot_wide_before_workload": rjson(os.path.join(d, "c4-boot.json")),
               "final_since_boot": rjson(os.path.join(d, "c4-final.json"))},
        "wakes": {c: wcycle(d, c) for c in ("1", "2")},
        "graphics_error_fault_classes": rjson(os.path.join(d, "errlog-classes.json")),
        # R11 (consultation H9): VM 102's macOS writes nothing to the serial console (R10 A1 serial.log 0 bytes): an
        # empty capture is no panic coverage; the boot identity is re-read at every wake (gx rt) instead
        "panic_telemetry": (("serial console capture (owned invocation; panic text is a monitor STOP)"
                             if os.path.getsize(os.path.join(d, "serial.log")) > 0 else
                             "unavailable (serial empty: the guest writes nothing to the serial console); a reboot is "
                             "caught by gx rt's boot-identity read at each wake and by tfinal")
                            if serial and os.path.exists(os.path.join(d, "serial.log")) else
                            "unavailable: VM 102 has no serial socket (S0); evidence qualified to the observed QEMU "
                            "process, the qdev-host process and the guest probes"),
        "monitor_end": (rjson(os.path.join(d, "mon-arm.json")) or {}).get("end"),
        "watcher_cleanup": wcleanup(d),
    }
    # R4 F2: a confirmed violation is a failure of this arm (the backstop of the live latch); insufficient burst
    # exposure and unscored phases/comparisons are explicit and outside part-1 acceptance
    viol = sorted([f"{n}: abs dA/dN {r['rate']:.3f} > {ABS_RATE}" for n, r in rows.items() if r.get("abs") == "fail"] +
                  [f"{n}: rel {r['rel']['ratio']:.3f} > {REL_RATE} x {r['rel_match']['arm']}" for n, r in rows.items()
                   if r.get("rel", {}).get("result") == "fail"])
    unscored = {n: r["why"] for n, r in rows.items() if not r.get("valid")}
    rel_unscored = {n: r["rel"].get("why") for n, r in rows.items() if r.get("rel", {}).get("result") == "unscored"}
    thin = {n: r["exposure"] for n, r in rows.items() if r.get("exposure", "ok") != "ok"}
    # R9 F3: a cycle whose sleep/wake receipts are missing or failed is unresolved (never credit)
    swu = {c: w["unresolved"] for c, w in acc["wakes"].items() if w["unresolved"]}
    acc["acceptance"] = {
        "c2a_violations": viol,
        "c2a": "FAIL" if viol else ("PASS on the scored phases" if rows and not unscored else "INCOMPLETE"),
        "outside_part1_acceptance": {"unscored_phases": unscored, "unscored_relative": rel_unscored,
                                     "thin_bursts": thin, "unresolved_sleep_wake": swu},
        "part1_credit": ("none (violation)" if viol else "none (STOP)" if acc["stop"]["stopped"] else
                         f"none (watcher cleanup {acc['watcher_cleanup']['disposition']})"
                         if acc["watcher_cleanup"]["disposition"] != "DISARMED" else
                         "full" if rows and not (unscored or rel_unscored or thin or swu)
                         else "partial (see outside_part1_acceptance)"),
    }
    wjson(os.path.join(d, "score.json"), acc)
    print(json.dumps({"arm": a.arm, "stopped": acc["stop"]["stopped"], "abs": acc["c2a_abs"],
                      "exposure": acc["burst_exposure"], "violations": viol}, sort_keys=True))
    if viol:
        print(f"FAIL: confirmed C2a violation(s) in {a.arm}: {viol}")
        return 4
    return 0


def final(a):
    """R4 F2: C3 over completed arms only: an arm counts with its completion record (phase/arm-X.done), its score and
    no STOP in it; any latch (L126.STOP or PANEL.STOP) at the time of `final` withholds part-1 acceptance"""
    arms = ("A1", "B1", "A2", "B2")
    sc = {x: rjson(os.path.join(a.ad, x, "score.json")) for x in arms}
    done = {x: bool(a.pd) and os.path.exists(os.path.join(a.pd, f"arm-{x}.done")) for x in arms}
    latches = [p for p in (a.seqstop, a.panelstop) if p and os.path.exists(p)]
    out = {"arms": {x: (None if sc[x] is None else {"stopped": sc[x]["stop"]["stopped"], "completed": done[x],
                                                  "acceptance": sc[x].get("acceptance")}) for x in arms},
           "latches": latches}
    missing = [x for x in arms if sc[x] is None]
    notdone = [x for x in arms if not done[x]]
    stopped = [x for x in arms if sc[x] is not None and sc[x]["stop"]["stopped"]]
    viol = [x for x in arms if sc[x] is not None and (sc[x].get("acceptance") or {}).get("c2a_violations")]
    # R7 F1: an arm counts only with its checked watcher cleanup DISARMED (read again from watch-stop.txt, not only
    # from the score record)
    unclean = {x: wcleanup(os.path.join(a.ad, x))["disposition"] for x in arms}
    unclean = {x: k for x, k in unclean.items() if k != "DISARMED"}
    out["watcher_cleanup"] = {x: wcleanup(os.path.join(a.ad, x)) for x in arms}
    if not a.pd or not a.seqstop or not a.panelstop:
        out["c3"] = {"result": "INCONCLUSIVE", "why": "final needs --pd, --seqstop and --panelstop (completion and latch state)"}
    elif latches:
        out["c3"] = {"result": "INCONCLUSIVE", "why": f"a latch exists ({latches}): no part-1 acceptance from this window"}
    elif missing or notdone or stopped or viol or unclean:
        out["c3"] = {"result": "INCONCLUSIVE", "why": f"arms without a score {missing}, without a completion record "
                                                      f"{notdone}, stopped {stopped}, with a C2a violation {viol}, "
                                                      f"watcher cleanup not DISARMED {unclean}"}
    else:
        # R5 F3: the filed eligibility per arm BEFORE the intersection: a valid phase with sufficient burst exposure
        # (a thin burst, recorded outside part-1 acceptance by `score`, never enters the pooled sums)
        valid = {x: {n for n, r in sc[x]["phases"].items() if r.get("valid") and r.get("exposure", "ok") == "ok"}
                 for x in arms}
        common = sorted(set.intersection(*valid.values()))
        # R7 (W): a phase enters C3 only with a steady display in every arm (the recorded state at both marks equal,
        # no display-sleep transition inside the phase) and the same state in all four arms (the listener-free display
        # sleeps by itself; display interrupt traffic differs between on and off)
        def dstate(r):
            v = r.get("display") or {}
            tr = v.get("transitions")
            return v.get("begin") if v.get("begin") in ("on", "off") and v.get("end") == v.get("begin") and tr == [] \
                else f"{v.get('begin')}/{v.get('end')}/{'?' if tr is None else len(tr)} transitions"
        disp = {n: {x: dstate(sc[x]["phases"][n]) for x in arms} for n in common}
        dexcl = {n: dd for n, dd in disp.items() if len(set(dd.values())) != 1 or next(iter(dd.values())) not in ("on", "off")}
        common = [n for n in common if n not in dexcl]
        R = {}
        for x in arms:
            dn = sum(sc[x]["phases"][n]["dN"] for n in common)
            dc = sum(sc[x]["phases"][n]["dcpu_ticks"] for n in common)
            R[x] = dc / dn if dn else None
        c3 = {"common_phases": common, "R_ticks_per_raise": R, "limit": C3_LIMIT, "spread_max": C3_SPREAD,
              "display_states": {n: next(iter(disp[n].values())) for n in common}, "display_excluded": dexcl}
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


# R11c addendum 5 (a): a content-identity ref (role cfg: VM 102's -readconfig tb/mem 102.cfg, which every qdev-host restart
# rewrites with identical bytes under a new inode; R11b B1) is the same object when these keys are equal; its dev, ino and
# mtime_ns are recorded, not identity.  One key set for the running check (tuple) and the pre-submit check (tuple-pin).
CONTENT_KEYS = ["real", "kind", "size", "sha256"]


def ref_cmp(refs):
    """the pre-submit comparison form of a refs list: a content-identity ref reduced to path, role, identity and
    CONTENT_KEYS; every other ref (immutable, mutable, their backing chains) whole, as before"""
    if not isinstance(refs, list):
        return refs
    return [{k: r.get(k) for k in ["path", "role", "identity"] + CONTENT_KEYS}
            if isinstance(r, dict) and r.get("identity") == "content" else r for r in refs]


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


CONF_DISK = re.compile(r"^((?:" + "|".join(CONF_VM_DISKS) + r")\d+): (\S+)", re.M)


def cl_drives(argv):
    """the command line's PVE drives by key: -drive id=drive-<key>,file=F, or -blockdev JSON whose node-name is
    drive-<key> (VM 102's real shape, L117 scope-C capture R5E 10:55Z: throttle -> raw -> host_device filename) ->
    {key: [files]} (a key that appears twice keeps both: a duplicate is a failure)"""
    out = {}
    for j in range(len(argv) - 1):
        if argv[j] == "-drive":
            d = opts(argv[j + 1])
            if d.get("id", "").startswith("drive-") and d.get("file"):
                out.setdefault(d["id"][6:], []).append(d["file"])
        elif argv[j] == "-blockdev" and argv[j + 1].lstrip().startswith("{"):
            o = json.loads(argv[j + 1])
            if str(o.get("node-name", "")).startswith("drive-"):
                fs = sorted({f for f, _ in json_files(o)})
                out.setdefault(o["node-name"][6:], []).extend(fs if fs else [None])
    return out


def pvesm_path(vol):
    """a PVE volume id's full path (pvesm path), or the absolute path itself"""
    if vol.startswith("/"):
        return vol
    p = run_ok(["pvesm", "path", vol], 30).strip()
    if not p.startswith("/") or "\n" in p:
        raise ValueError(f"pvesm path {vol}: [{p[:200]}] is not one absolute path")
    return p


def conf_disks(cfg, argv, refs, errs):
    """R4 F4: every disk VM 102's qm config attaches (efidiskN/virtioN/scsiN/sataN/ideN/tpmstateN; a cdrom is not a
    disk) is resolved to its FULL path (pvesm path) and must be the file of the command line's PVE drive of that key
    (-drive id=drive-<key> or -blockdev node-name drive-<key>), compared by real path, and resolved in refs.  A basename
    is never enough: another storage's volume with the same name fails."""
    out, have = [], {}
    for r in refs:
        have.setdefault(os.path.realpath(r["path"]), r)
    drives = cl_drives(argv)
    for key, val in CONF_DISK.findall(cfg):
        vol, o = val.split(",", 1)[0], opts(val)
        if o.get("media") == "cdrom" or vol == "none":
            continue
        try:
            want = pvesm_path(vol)
        except (OSError, ValueError, subprocess.TimeoutExpired) as e:
            errs.append(f"configured disk {key} ({vol}): its full path is not resolved: {e}")
            continue
        fs = drives.get(key, [])
        if len(fs) != 1 or not fs[0]:
            errs.append(f"configured disk {key} ({vol} = {want}): {len(fs)} drive file(s) {fs} under id/node-name "
                        f"drive-{key} in the QEMU command line (want exactly 1)")
            continue
        f = fs[0]
        if os.path.realpath(f) != os.path.realpath(want):
            errs.append(f"configured disk {key} ({vol}) is drive file {f} ({os.path.realpath(f)}): not the volume's "
                        f"full path {want} ({os.path.realpath(want)})")
        elif os.path.realpath(f) not in have:
            errs.append(f"configured disk {key} ({vol}) file {f} was not resolved")
        else:
            r = have[os.path.realpath(f)]
            out.append({"key": key, "volume": vol, "path": want, "file": f, "real": os.path.realpath(f),
                        "role": r["role"], "identity": r["identity"]})
    return out, errs


def rc_stanzas(path):
    """the sections of a -readconfig file: [(kind, id, {key: value})] (QEMU's ini syntax: [kind "id"], key = "value")"""
    secs, cur = [], None
    with open(path, errors="replace") as f:
        for ln in f:
            s = ln.strip()
            if not s or s.startswith("#"):
                continue
            m = re.fullmatch(r'\[([A-Za-z0-9_-]+)(?:\s+"([^"]*)")?\]', s)
            if m:
                cur = (m.group(1), m.group(2), {})
                secs.append(cur)
                continue
            m = re.fullmatch(r'([A-Za-z0-9_.-]+)\s*=\s*"([^"]*)"', s)
            if not m or cur is None:
                raise ValueError(f"{path}: an unparsed line [{s[:120]}]")
            cur[2][m.group(1)] = m.group(2)
    return secs


def rc_review(argv, errs):
    """R4 F4: every -readconfig stanza reviewed: `device` stanzas and `object` memory backends without a file
    (memfd/ram) introduce no storage; a `drive` stanza introduces a disk (returned for binding); anything else is an
    unreviewed stanza and fails the pin"""
    rec, disks = [], []
    for j in range(len(argv) - 1):
        if argv[j] != "-readconfig":
            continue
        try:
            secs = rc_stanzas(argv[j + 1])
        except (OSError, ValueError) as e:
            errs.append(f"-readconfig {argv[j + 1]}: {e}")
            continue
        for kind, sid, kv_ in secs:
            if kind in RC_SECTIONS_OK and not ({"drive", "romfile"} & set(kv_)):
                v = "no storage"
            elif kind == "object" and kv_.get("qom-type") in RC_MEM_OK and "mem-path" not in kv_:
                v = f"memory backend {kv_.get('qom-type')} (no file)"
            elif kind == "drive" and kv_.get("file"):
                disks.append((kv_["file"], "ro" if truthy(kv_.get("readonly", "")) else "disk"))
                v = f"introduces disk {kv_['file']}"
            else:
                v = "UNREVIEWED"
                errs.append(f"-readconfig {argv[j + 1]}: stanza [{kind} {sid or ''}] {sorted(kv_)} is not a reviewed "
                            f"storage-free stanza")
            rec.append({"file": argv[j + 1], "kind": kind, "id": sid, "keys": sorted(kv_), "review": v})
    return rec, disks


def scope_c(rec, cfg, vmdir, errs):
    """R4 F4: every writable input (mutable disk or firmware vars) is VM 102's own: a configured disk bound by key, or
    a drive named in VM 102's `args:` / a -readconfig drive stanza with a full path under VM 102's image dir"""
    bound = {c["real"] for c in rec["conf_disks"]}
    argl = re.search(r"^args: (.*)$", cfg, re.M)
    named = {os.path.realpath(opts(x).get("file", "")) for x in
             re.findall(r"-drive\s+'?([^' ]+)", argl.group(1))} if argl else set()
    named |= {os.path.realpath(f) for f, _ in rec.get("rc_disks", [])}
    vd = os.path.realpath(vmdir) + os.sep
    out = []
    for r in rec["refs"]:
        if r["identity"] != "mutable":
            continue
        rp = os.path.realpath(r["path"])
        if rp in bound:
            why = "configured VM 102 disk (bound by key and full path)"
        elif rp in named and rp.startswith(vd):
            why = f"VM 102 args/readconfig drive under {vmdir}"
        else:
            errs.append(f"writable {r['role']} {r['path']} ({rp}) is outside scope C (neither a bound VM 102 disk nor "
                        f"a VM 102 args drive under {vmdir})")
            continue
        out.append({"path": r["path"], "real": rp, "scope_c": why})
    return out


def hook_chain(cfg, a, errs):
    """R4 F4: the effective hook chain of VM 102's start/stop path: hookscript volume -> its file (pinned sha) ->
    /usr/sbin/qdevctl hook (pinned sha) -> previous_hookscript of the strictly decoded VM json (null admitted only)"""
    r = {}
    m = re.search(r"^hookscript: (\S+)", cfg, re.M)
    r["volume"] = m.group(1) if m else None
    if r["volume"] != a.hook_vol:
        errs.append(f"hookscript [{r['volume']}] is not the admitted {a.hook_vol}")
        return r
    try:
        r["path"] = pvesm_path(r["volume"])
        r["sha256"] = sha256(r["path"])
        r["qdevctl"] = a.qdevctl
        r["qdevctl_sha256"] = sha256(a.qdevctl)
        with open(a.vmjson) as f:
            j = json.load(f)
        if not isinstance(j, dict) or "previous_hookscript" not in j:
            raise ValueError(f"{a.vmjson}: no previous_hookscript key in a JSON object")
        r["previous_hookscript"] = j["previous_hookscript"]
        r["vmjson"], r["vmjson_sha256"] = a.vmjson, sha256(a.vmjson)      # R5 F4: the hook input's content, pinned
    except (OSError, ValueError, subprocess.TimeoutExpired) as e:
        errs.append(f"hook chain: {e}")
        return r
    if r["sha256"] != a.hook_sha:
        errs.append(f"hookscript {r['path']} is {r['sha256']}, not the reviewed {a.hook_sha}")
    if r["qdevctl_sha256"] != a.qdevctl_sha:
        errs.append(f"{a.qdevctl} is {r['qdevctl_sha256']}, not the reviewed {a.qdevctl_sha}")
    if r["previous_hookscript"] is not None:
        errs.append(f"previous_hookscript {r['previous_hookscript']!r}: an unreviewed link in the hook chain")
    return r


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
    rec["readconfig_review"], rc_disks = rc_review(rec["argv"], errs)       # R4 F4: disks a -readconfig introduces
    rec["rc_disks"] = rc_disks
    for x in rc_disks:
        if x not in refs:
            refs.append(x)
    rec["refs"] = []
    for path, role in refs:
        try:
            rec["refs"].append(ref_id(path, role))
        except (OSError, ValueError, subprocess.TimeoutExpired) as e:
            errs.append(f"{role} {path}: {e}")
    if not any(r["role"] == "disk" for r in rec["refs"]):
        errs.append("no disk in the QEMU command line (a missing disk match is a failure, not an empty chain)")
    rec["conf_disks"], errs = conf_disks(rec["qm_config"], rec["argv"], rec["refs"], errs)
    rec["scope_c_writable"] = scope_c(rec, rec["qm_config"], a.vmdir, errs)           # R4 F4
    rec["hook_chain"] = hook_chain(rec["qm_config"], a, errs)                         # R4 F4
    # R5 (VM 102 config change, coordinator 15:19Z): each pinned -readconfig input must be on the command line and hash
    # to its post-change value
    rcs = [rec["argv"][j + 1] for j in range(len(rec["argv"]) - 1) if rec["argv"][j] == "-readconfig"]
    for pin in a.rc_pin or []:
        path, _, want = pin.partition("=")
        if not re.fullmatch(r"[0-9a-f]{64}", want):
            errs.append(f"readconfig pin {path}: [{want}] is not a sha256")
        elif path not in rcs:
            errs.append(f"readconfig pin {path}: not a -readconfig of the command line {rcs}")
        elif sha256(path) != want:
            errs.append(f"readconfig pin {path}: sha256 {sha256(path)} is not the post-change value {want}")
    # R5 F4: before a restart can boot VM 102, the writable tuple re-resolved now must equal S0's pins: the config and
    # its command line, the readconfig review and contents, every referenced object's identity, the configured volume
    # resolutions, the scope-C writable set and the hook chain (hookscript, qdevctl, the VM json)
    if a.against and not errs:
        try:
            with open(a.against) as f:
                s0 = json.load(f)
        except (OSError, ValueError) as e:
            errs.append(f"the S0 pin {a.against}: {e}")
            s0 = {}
        def stable(x):     # the allocation a guest write changes (qemu-img actual-size, dirty-flag) is not identity
            if isinstance(x, dict):
                return {k: stable(v) for k, v in x.items() if k not in ("actual-size", "dirty-flag")}
            return [stable(v) for v in x] if isinstance(x, list) else x
        for k in ("qm_config", "argv", "qemu_sha256", "readconfig_review", "rc_disks", "refs", "conf_disks",
                  "scope_c_writable", "hook_chain"):
            p0, p1 = s0.get(k), rec.get(k)
            if k == "refs":                 # R11c addendum 5 (a): content refs by their content keys (ref_cmp)
                p0, p1 = ref_cmp(p0), ref_cmp(p1)
            if s0 and stable(p0) != stable(p1):
                errs.append(f"pre-submit: {k} differs from the S0 pin (a drift after S0; the boot is not submitted)")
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
            keys = CONTENT_KEYS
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
    # R4 F4: the configured-disk full paths and the hook chain, again, against the pin
    h, herrs = pin.get("hook_chain") or {}, []
    try:
        cfg = run_ok(["qm", "config", pin["vmid"]])
        if cfg != pin["qm_config"]:
            errs.append("qm config 102 differs from the S0 pin")
        for c in pin.get("conf_disks", []):
            if os.path.realpath(pvesm_path(c["volume"])) != c["real"]:
                errs.append(f"configured disk {c['key']} ({c['volume']}) no longer resolves to {c['real']}")
        hn = hook_chain(cfg, argparse.Namespace(hook_vol=h.get("volume"), hook_sha=h.get("sha256"),
                                                qdevctl=h.get("qdevctl"), qdevctl_sha=h.get("qdevctl_sha256"),
                                                vmjson=a.vmjson), herrs)
        res["hook_chain"] = hn
        errs += herrs
    except (OSError, ValueError, KeyError, subprocess.TimeoutExpired) as e:
        errs.append(f"S0 pin re-check (qm config, disks, hook chain): {e}")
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
    # R11 (consultation H2): VM 102's ESP config loads the GL transport kext dev.uniqvgpu.armgl (UniqVGPUArmGL, the
    # third consumer of INTID 0x25 in qdev-host's XNU model, L126 07:22Z note): admitted as exactly one loaded-kext record
    # of that name; every other line naming uniq-vgpu/virgl (dev.uniqvgpu.armbridge, armaccel, a second armgl, a
    # warning or an unparsed line) is a bridge line and fails
    def isgl(x):
        m = KMUTIL_RE.match(x)
        return bool(m) and m.group(1) == GL_BUNDLE
    def isani(x):
        m = KMUTIL_RE.match(x)
        return bool(m) and m.group(1) == ANI_BUNDLE
    gl = [x for x in L if isgl(x)]
    ani = [x for x in L if isani(x)]
    # R11: a line naming Graft also fails: a VM 102 boot on 12-11 carried "the dormant G0 probe: Graft-arm64e 0.4.0
    # (active) + dev.uniqvgpu.armaccel" (L117 R5f s0.out l.5); armaccel is a bridge line already, Graft's bundle id is
    # not on record, so its name is matched (kmutil lists kexts only: a Graft system extension is not seen here)
    rec = {"bundles": {}, "bridge_lines": [x for x in L if (BRIDGE_RE.search(x) or re.search(r"graft", x, re.I))
                                           and not isgl(x) and not isani(x)]}
    for b in STOCK_BUNDLES:
        hits = [x for x in L if b in x.split()]
        if len(hits) != 1:
            return fail(f"{b}: {len(hits)} loaded entries (want exactly 1)", a.out, rec)
        m = KMUTIL_RE.match(hits[0])          # R4 F4: an actual loaded record with its UUID, never a bundle-looking token
        if not m or m.group(1) != b:
            return fail(f"{b}: [{hits[0].strip()[:200]}] is not a loaded-kext record (index refs address size wired "
                        f"name (version) UUID <linked>) with a UUID", a.out, rec)
        rec["bundles"][b] = {"line": hits[0].strip(), "version": m.group(2), "uuid": m.group(3).upper()}
    if rec["bridge_lines"]:
        return fail(f"a uniq-vgpu/virgl/Graft bundle other than the admitted {GL_BUNDLE} record (and the recorded "
                    f"{ANI_BUNDLE} record) is loaded or named: "
                    f"{rec['bridge_lines'][:3]}", a.out, rec)
    if len(gl) != 1:
        return fail(f"{GL_BUNDLE}: {len(gl)} loaded-kext records (want exactly 1: VM 102's ESP config enables it)", a.out, rec)
    m = KMUTIL_RE.match(gl[0])
    rec["gl"] = {"bundle": GL_BUNDLE, "line": gl[0].strip(), "version": m.group(2), "uuid": m.group(3).upper()}
    # the anisette kext: recorded (0 or 1 exact record of the ESP's version); two records or another version fail
    if len(ani) > 1:
        return fail(f"{ANI_BUNDLE}: {len(ani)} loaded-kext records (want at most 1)", a.out, rec)
    rec["ani"] = None
    if ani:
        m = KMUTIL_RE.match(ani[0])
        rec["ani"] = {"bundle": ANI_BUNDLE, "line": ani[0].strip(), "version": m.group(2), "uuid": m.group(3).upper()}
        if m.group(2) != ANI_VERSION:
            return fail(f"{ANI_BUNDLE} version {m.group(2)} is not the ESP's {ANI_VERSION}", a.out, rec)
    if a.pin and os.path.exists(a.pin):
        p = rjson(a.pin)
        if not p or {k: v["uuid"] for k, v in p["bundles"].items()} != {k: v["uuid"] for k, v in rec["bundles"].items()}:
            return fail(f"the stock bundle UUIDs differ from the first boot's {a.pin}", a.out, rec)
        # R11: no desk record of VM 102's armgl exists; P0 (A1, the window's first boot) records it and every later arm
        # must match its version and UUID
        if not isinstance(p.get("gl"), dict) or (p["gl"].get("version"), p["gl"].get("uuid")) != (rec["gl"]["version"], rec["gl"]["uuid"]):
            return fail(f"{GL_BUNDLE} ({rec['gl']['version']}) {rec['gl']['uuid']} differs from the first boot's {a.pin}",
                        a.out, rec)
        pa, ra = p.get("ani", "absent-key"), rec["ani"]
        if (pa is None) != (ra is None) or (ra is not None and (not isinstance(pa, dict) or pa.get("uuid") != ra["uuid"])):
            return fail(f"{ANI_BUNDLE} {'absent' if ra is None else ra['uuid']} differs from the first boot's {a.pin} "
                        f"({'absent' if pa is None else pa.get('uuid') if isinstance(pa, dict) else pa})", a.out, rec)
    rec["ok"] = True
    wjson(a.out, rec, "x")
    if a.pin and not os.path.exists(a.pin):
        wjson(a.pin, rec, "x")
    print("STOCK DRIVER OK: " + "; ".join(f"{k} {v['uuid']}" for k, v in rec["bundles"].items())
          + f"; {GL_BUNDLE} ({rec['gl']['version']}) {rec['gl']['uuid']}; "
          + (f"{ANI_BUNDLE} ({rec['ani']['version']}) {rec['ani']['uuid']} recorded" if rec["ani"] else f"{ANI_BUNDLE} absent")
          + "; no other uniq-vgpu/virgl/Graft bundle")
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


def spec_cells(sp):
    """ioreg IOInterruptSpecifiers `(<hex>[,<hex>...])` -> [[cell, cell, ...], ...] (little-endian 32-bit cells)"""
    items = re.findall(r"<([0-9A-Fa-f]*)>", sp)
    if not items or re.sub(r"<[0-9A-Fa-f]*>|[(),\s]", "", sp):
        raise ValueError(f"IOInterruptSpecifiers [{sp}] is not a list of OSData values")
    out = []
    for h in items:
        if len(h) == 0 or len(h) % 8:
            raise ValueError(f"IOInterruptSpecifiers item <{h}> is not whole 32-bit cells")
        out.append(tuple(int.from_bytes(bytes.fromhex(h[i:i + 8]), "little") for i in range(0, len(h), 8)))
    return out


def irqs(a):
    rec = {}
    try:
        rec["gfx"] = ioreg_nub(a.gfx, "gfx", "AppleParavirtGPU")
        rec["iosurface-mapper"] = ioreg_nub(a.map, "iosurface-mapper", "IOSurfaceParavirtMapperDevice")
    except (OSError, ValueError) as e:
        return fail(str(e), a.out, rec)
    rec["shared"] = rec["gfx"]["specifiers"] == rec["iosurface-mapper"]["specifiers"]
    # R4 F4: the filed F5 tuple: both nubs carry exactly the route <0x25 1> (OSData: little-endian 32-bit cells) behind
    # the same interrupt controller; a false `shared` or another route fails
    try:
        for k in ("gfx", "iosurface-mapper"):
            rec[k]["route"] = [list(c) for c in spec_cells(rec[k]["specifiers"])]
    except ValueError as e:
        return fail(str(e), a.out, rec)
    rec["route_expected"] = [list(x) for x in F5_ROUTE]
    if not rec["shared"] or rec["gfx"]["controllers"] != rec["iosurface-mapper"]["controllers"]:
        return fail(f"the F5 nubs do not share one route (shared {rec['shared']}; controllers {rec['gfx']['controllers']} / "
                    f"{rec['iosurface-mapper']['controllers']})", a.out, rec)
    for k in ("gfx", "iosurface-mapper"):
        if rec[k]["route"] != rec["route_expected"]:
            return fail(f"{k}: route {rec[k]['route']} is not the filed F5 route {rec['route_expected']}", a.out, rec)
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
    cut, bid = None, None
    if a.gnow:                     # R4 F5: a boot-wide query records its credited cutoff (the guest clock it ran at)
        # R6 F4: and the boot it ran in (its own kern.boottime / kern.bootsessionuuid read), which must be the arm's
        # authenticated boot (--idrec: the gx id record)
        m = re.fullmatch(r"GNOW=(\d+) BOOT=(\d+) BOOTUUID=([0-9A-Fa-f]{8}(?:-[0-9A-Fa-f]{4}){3}-[0-9A-Fa-f]{12})", L[0]) \
            if L else None
        if not m:
            return fail("no 'GNOW=<guest epoch> BOOT=<epoch> BOOTUUID=<uuid>' line before the log header: the cutoff and "
                        "its boot are not recorded", a.out)
        cut, L = int(m.group(1)), L[1:]
        bid = {"boot_epoch": int(m.group(2)), "boot_uuid": m.group(3).upper()}
        idr = rjson(a.idrec) if a.idrec else None
        if not idr or idr.get("ok") is not True or not isinstance(idr.get("boot_epoch"), int) \
                or not isinstance(idr.get("boot_uuid"), str):
            return fail(f"no passed authenticated boot record (--idrec {a.idrec})", a.out, bid)
        if bid != {"boot_epoch": idr["boot_epoch"], "boot_uuid": idr["boot_uuid"].upper()} \
                or bid["boot_epoch"] != a.boot_epoch:
            return fail(f"the query ran in boot {bid['boot_uuid']} at {bid['boot_epoch']}, not the arm's authenticated "
                        f"boot {idr['boot_uuid']} at {idr['boot_epoch']} (--boot-epoch {a.boot_epoch})", a.out, bid)
        # R5 F6: a credited interval: from (at or before) the authenticated boot epoch to a cutoff after it and after
        # any earlier credited cutoff of this boot, from a complete read (the captured stderr, the disk-log discipline)
        if a.boot_epoch is None or a.since is None or a.since > a.boot_epoch:
            return fail(f"the query start {a.since} does not cover the authenticated boot epoch {a.boot_epoch}", a.out)
        if cut <= a.boot_epoch:
            return fail(f"the cutoff {cut} is not after the authenticated boot epoch {a.boot_epoch}: stale", a.out)
        if a.prior_cutoff is not None and cut <= a.prior_cutoff:
            return fail(f"the cutoff {cut} is not after the prior credited cutoff {a.prior_cutoff}", a.out)
        if not a.err:
            return fail("no captured stderr (--err): the read is not proven complete", a.out)
        try:
            w = [x for x in body(a.err) if READ_WARN.search(x)]
        except OSError as e:
            return fail(f"the captured stderr is unreadable: {e}", a.out)
        if w:
            return fail(f"the log read reported incompleteness: {w[:2]}", a.out)
    if not L or not L[0].startswith("Timestamp"):
        return fail("no compact log header: the collection is not proven", a.out)
    rx = re.compile(re.escape(a.pat), re.I if a.icase else 0)
    E, ns = L[1:], 0
    if a.self_pred is not None:    # R11 C4: the log tool's own record of THIS query (its exact shape), nothing else
        if not a.self_pred:
            return fail("--self-pred is empty", a.out)
        arg = "'--predicate' '" + a.self_pred + "'"
        E = [x for x in L[1:] if not (SELF_REC.match(x) and arg in SELF_REC.match(x).group("args"))]
        ns = len(L) - 1 - len(E)
    if a.proc is not None or a.strict:   # R11 C4 (consultation H1): the producer column of each compact entry
        P = [(x, COMPACT_RE.match(x)) for x in E]
        bad = [x for x, m in P if not m]
        if a.strict and bad:
            return fail(f"{len(bad)} body line(s) are neither the header nor a compact log entry (fail closed): "
                        f"{[x[:160] for x in bad[:2]]}", a.out)
        if a.proc is not None:
            E = [x for x, m in P if m and m.group("proc") == a.proc]
    n = sum(bool(rx.search(x)) for x in E)
    rec = {"pattern": a.pat, "icase": a.icase, "entries": len(L) - 1 - ns, "matches": n, "cutoff_guest_epoch": cut,
           "since_guest_epoch": a.since}
    if a.self_pred is not None:
        rec.update({"self_records": ns, "self_pred": a.self_pred})
    if a.proc is not None:
        rec.update({"proc": a.proc, "proc_entries": len(E)})
    if bid:
        rec.update(bid)
    if a.min is not None and n < a.min:
        return fail(f"{n} line(s) match {a.pat!r} (want >= {a.min})", a.out, rec)
    if a.max is not None and n > a.max:
        return fail(f"{n} line(s) match {a.pat!r} (want <= {a.max})", a.out, rec)
    rec["ok"] = True
    wjson(a.out, rec, "x")
    print(f"LOG OK: {n} of {len(E)} {a.proc + ' ' if a.proc else ''}entries match {a.pat!r}"
          + (f" ({ns} self record(s) of the query dropped)" if a.self_pred is not None else ""))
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
    # R7 (W): --expect any records the state (the per-phase display state for C3) without a want
    if a.expect != "any" and rec["state"] != a.expect:
        return fail(f"frame state {rec['state']} (want {a.expect}): {line}", a.out, rec)
    rec["ok"] = True
    wjson(a.out, rec, "x")
    print(f"FRAME OK: {line} ({why})")
    return 0


# R9 F2 (ruling 202703Z finding 2): the lock witness is the sequence's lockstate()/lockparse(), a byte-identical copy of
# L117's (l117-icons-arm.sh 1c747968 lines 157-229, Codex rulings 200435Z / 203149Z finding 1; coordinator: one parser
# in both lanes).  `dset --lock` receives its one-line record; the decision field is screen_locked, the others are the
# record.  A record that is not exactly lockstate's shape is unknown.
LOCKREC_RE = re.compile(r"console_user=(\S+) on_console=(Yes|\?) screen_locked=(yes|no|unknown) ioreg_rc=(\S+) "
                        r"sessions=(\S+) console_sessions=(\S+) user_match=(yes|no) lock_key=(\S+) "
                        r"console_locked=(Yes|No|\?) parse=(\S+)")
LOCKREC_KEYS = ("console_user", "on_console", "screen_locked", "ioreg_rc", "sessions", "console_sessions", "user_match",
                "lock_key", "console_locked", "parse")


def lockrec(s):
    """lockstate()'s one-line record -> its fields (screen_locked = the decision); anything else -> unknown"""
    m = LOCKREC_RE.fullmatch(s or "")
    if not m:
        return {"screen_locked": "unknown", "lock_record": s, "lock_record_ok": False}
    r = dict(zip(LOCKREC_KEYS, m.groups()))
    r.update(lock_record=s, lock_record_ok=True)
    return r


def dset(a):
    """R8 (b): the owner's VM 102 guest settings on this boot, from G_DSET (L117 R5n's SETREAD output lines; R9: the
    complete ioreg -w0 registry lines): pmset rc 0 and every "P| displaysleep N" line N = 0 (at least one); idle rc 0
    and idleTime [0]; the lock witness (--lock: lockstate()'s record on this body, R9 F2) screen_locked=no.  Anything
    else fails."""
    try:
        L = body(a.body)
    except OSError as e:
        return fail(f"dset body: {e}", a.out)
    first = lambda rx: next((m for m in (re.match(rx, x) for x in L) if m), None)
    pm, idl = first(r"pmset rc=(\d+)$"), first(r"idle rc=(\d+) idleTime=\[(.*)\]$")
    ds = [int(m.group(1)) for m in (re.match(r"P\| *displaysleep +(\d+)", x) for x in L) if m]
    lw = lockrec(getattr(a, "lock", None))
    lock = lw["screen_locked"]
    al = first(r"autolock rc=(\d+) value=\[(.*)\]$")
    rec = {"pmset_rc": pm and int(pm.group(1)), "displaysleep": ds,
           "idle_rc": idl and int(idl.group(1)), "idleTime": idl and idl.group(2).strip(),
           "pmset_lines": sum(x.startswith("P| ") for x in L), "body_sha": sha256(a.body),
           # R9 observation (recorded, not a gate): loginwindow's autoLoginUserScreenLocked (L117 R5n lockdiag: =1
           # locks the console at autologin); None = no such line in the body
           "autologin_screen_locked": al and {"rc": int(al.group(1)), "value": al.group(2).strip()}}
    rec.update(lw)
    why = []
    if not (pm and pm.group(1) == "0" and ds and all(x == 0 for x in ds)):
        why.append(f"idle display sleep is not off (pmset rc {rec['pmset_rc']}, displaysleep {ds})")
    if not (idl and idl.group(1) == "0" and idl.group(2).strip() == "0"):
        why.append(f"the screen-saver idleTime is not 0 (rc {rec['idle_rc']}, [{rec['idleTime']}])")
    if lock != "no":
        why.append(f"{a.guser}'s console session is not shown unlocked (screen_locked {lock}; lockstate: "
                   f"{lw['lock_record']})")
    if why:
        return fail("the owner's guest settings are not in effect: " + "; ".join(why), a.out, rec)
    rec["ok"] = True
    wjson(a.out, rec, "x")
    print(f"SETTINGS OK: displaysleep {ds} idleTime 0 {a.guser} on console unlocked")
    return 0


def dedge(a):
    """R8 (a): the bound qdev-host's journal display edge after a sleep/wake call: the live follower's display.tsv (real
    edges only, R8 (d)) holds an edge to --state ('off' after the sleep call, 'on' after the wake call) at or after
    --since; an unreadable or malformed file fails.  The current state is the endpoint's (frame --expect), checked by
    the same step; a later edge (the listener-free display re-sleeps ~30 s after a wake) does not undo this edge"""
    rec = {"since": a.since, "want": a.state}
    if a.state not in ("on", "off") or a.since is None:
        return fail(f"dedge: --state on|off and --since are required ({a.state!r}, {a.since!r})", a.out, rec)
    DT = load_dt(a.armdir)
    if DT is None:
        return fail(f"{a.armdir}/display.tsv is unreadable or malformed: no journal edge to {a.state} is shown", a.out, rec)
    after = [(t, s) for t, s in DT if t >= a.since]
    rec["edges"] = [f"{t:.3f} {s}" for t, s in after]
    hit = [t for t, s in after if s == a.state]
    if not hit:
        return fail(f"no journal display edge to {a.state} after {a.since:.3f} (edges since: {rec['edges']})", a.out, rec)
    rec.update(ok=True, edge_t=hit[0])
    wjson(a.out, rec, "x")
    print(f"DISPLAY EDGE OK: {a.state} at {hit[0]:.3f} ({len(after)} edge(s) since {a.since:.3f})")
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


# ======================================================================================================= finding 5 (R4)
# Ported from L117 R5e l117-icons-arm.sh iso-gstate (sha ce64f853..., ruling 101325Z condition 3, 104945Z finding 3):
# the same one-call guest read, the same positive-witness, clock, fresh-boot, disk-fault and new-class rules.
UUIDRE_FULL = re.compile(r"[0-9A-Fa-f]{8}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{12}")


def gstate(a):
    """the console witness, guest clock and boot identity of the running boot (mode boot|pre|exit)"""
    try:
        L = body(a.body)
    except OSError as e:
        return fail(f"gstate body: {e}", a.out)
    kv_ = {}
    for x in L:
        if "=" in x:
            k, v = x.split("=", 1)
            kv_.setdefault(k, v)
    g = kv_.get
    rec = {"mode": a.gmode, "raw": L[:40]}
    CU, BT, BU, GN = g("console", ""), g("boot", ""), g("bootuuid", ""), g("now", "")
    SN, SU, SO, SL = g("cu_Name", ""), g("cu_kCGSSessionUserNameKey", ""), g("cu_kCGSSessionOnConsoleKey", ""), \
        g("cu_kCGSessionLoginDoneKey", "")
    NS, LR, LU, FI, WC = g("cu_sessions", ""), g("lw_root", ""), g("lw_user", ""), g("finder", ""), g("who_console", "")
    if not (re.fullmatch(r"[A-Za-z_][A-Za-z0-9_.-]*", CU) and BT.isdigit() and GN.isdigit() and UUIDRE_FULL.fullmatch(BU)
            and NS.isdigit() and LR.isdigit() and LU.isdigit() and FI.isdigit()):
        return fail(f"unparsed or incomplete guest state [{'|'.join(L)[:300]}]", a.out, rec)
    BT, GN, NS, LR, LU, FI = int(BT), int(GN), int(NS), int(LR), int(LU), int(FI)
    sk = abs(GN - int(a.hostnow))
    rec.update(console=CU, boot=BT, bootuuid=BU.upper(), guest_now=GN, host_now=int(a.hostnow), skew=sk,
               scutil={"name": SN, "user": SU, "sessions": NS, "on_console": SO, "login_done": SL},
               loginwindow={"root": LR, "user": LU}, finder=FI, who_console=WC, restart_epoch=a.epoch0)
    if sk > SKEW_S:
        return fail(f"the guest clock is {sk} s off the host clock (more than {SKEW_S} s)", a.out, rec)
    if not (BT <= GN and BT >= a.epoch0 - SKEW_S):
        return fail(f"stale boot: boottime {BT} is before the restart epoch {a.epoch0} (- {SKEW_S} s) or after the guest "
                    f"clock {GN}", a.out, rec)
    if CU == "root" and LR >= 1 and not WC and SN in ("", "loginwindow"):
        w = "loginwindow"
    elif CU != "root" and LU >= 1 and WC == CU and SN in ("", CU) and SO in ("", "TRUE"):
        w = f"session:{CU}"
    else:
        return fail("no positive console witness", a.out, rec)
    rec["witness"] = w
    rec["finder_session"] = (w == f"session:{a.guser}" and SN == a.guser and SU == a.guser and NS == 1 and SO == "TRUE"
                             and SL == "TRUE" and FI >= 1)
    if a.gmode in ("pre", "exit"):
        c = rjson(a.checked) if a.checked else None
        rec["checked_boot"] = (c or {}).get("bootuuid")
        if (a.gmode == "pre" or c) and rec["checked_boot"] != rec["bootuuid"]:
            return fail(f"the running boot {rec['bootuuid']} is not the arm's checked boot [{rec['checked_boot']}]",
                        a.out, rec)
    else:
        p = rjson(a.prevrec) if a.prevrec else None
        if a.prevrec:
            if not p or not p.get("bootuuid") or not isinstance(p.get("boot"), int):
                return fail(f"no previous-boot record ({a.prevrec})", a.out, rec)
            if p["bootuuid"] == rec["bootuuid"] or BT <= p["boot"]:
                return fail(f"stale boot: {rec['bootuuid']} at {BT} is not a boot after {p['bootuuid']} at {p['boot']}",
                            a.out, rec)
            rec["prev"] = {"file": a.prevrec, "bootuuid": p["bootuuid"], "boot": p["boot"]}
        else:
            rec["prev"] = None
        if not rec["finder_session"]:
            return fail(f"the expected account's ({a.guser}) active Finder session is not established ({w}; scutil "
                        f"{rec['scutil']}, finder {FI}): no workload, guarded exit, no A/B credit", a.out, rec)
    rec["ok"] = True
    wjson(a.out, rec, "x")
    print(f"GUEST STATE OK ({a.gmode}): {w} finder_session={rec['finder_session']} boot {rec['bootuuid']} at {BT} "
          f"skew {sk} s")
    return 0


DISK_ENTRY = re.compile(r"^\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d+ [A-Za-z][A-Za-z ] [^ ]+\[\d+:[0-9a-fA-F]+\]( |$)")
DISK_FAULT = re.compile(r"i/o error|corrupt|inconsisten|could not be repaired|unrepairable", re.I)
DISK_CODE = re.compile(r"(errno|error|err)[ =:]*(-?0x[0-9a-f]+|-?[0-9]+)|0x[0-9a-f]+")
# R5 F5: the reviewed VM 102 disk-log classes (normalised as `disklog` prints them; codes kept verbatim).  Source: L117's
# real raw bodies of 2026-12-11 and their operator reviews (A1 6082de4c..., review-A1.txt: the established boot noise;
# B1 9b7a8d5c..., review-B1.txt: the APFS checkpoint reload after A1's hard stop, no fsck/corruption/I/O error).
# (regex over the class line, label, admitted only after a joined hard stop)
DISK_REVIEWED = [(re.compile(x), lab, hs) for x, lab, hs in (
    (r"Df \(AppleVirtIOStorage\) \S*/AppleVirtIOUtilStorageDevice\.cpp::#:Driver not present yet for region = #, "
     r"not a failure \[codes:  \]", "virtio storage region probe (not a failure)", False),
    (r"Df \(apfs\) apfs_keybag_init:#: failed to initialize volume keybag, err = # \[codes: err = 2 \]",
     "volume keybag ENOENT (err 2)", False),
    (r"Df \(apfs\) getVolumeGroupMountFrom:#: disk#(s#)? nx_get_volume_group\([0-9A-F#-]+\) failed with error # "
     r"\[codes: error 2 \]", "no volume group (error 2)", False),
    (r"E \[com\.apple\.sandbox\.reporting:violation\] Sandbox: logd\(#\) deny\(#\) iokit-get-properties "
     r"iokit-class:AppleAPFSVolume property:RoleValue \[codes:  \]", "logd sandbox deny (RoleValue)", False),
    # R11 addendum 4: the shared variable class G-SANDBOX-MCSD-APFS-PROPS, C-SHAPE verbatim from the shared spec
    # (L117, SPEC-G-SANDBOX-MCSD-APFS-PROPS.txt 998af264, l.29) + this monitor's empty-codes suffix; admitted only
    # under the spec's G2(b)/(c) entry check in disklog() (MCSD_E below)
    (r"E \[com\.apple\.sandbox\.reporting:violation\] (# duplicate reports? for )?Sandbox: managedcorespotlightd\(#\) "
     r"deny\(#\) iokit-get-properties iokit-class:AppleAPFS(Snapshot|Volume|Container|ContainerScheme|Media) "
     r"property:(IOClassNameOverride|Ejectable|IOMediaIcon|Protocol Characteristics|Removable) \[codes:  \]",
     "G-SANDBOX-MCSD-APFS-PROPS", False),
    (r"Df \(apfs\) nx_mount:#: disk#(s#)? reloading after unclean unmount, checkpoint xid #, superblock xid # "
     r"\[codes:  \]", "APFS checkpoint reload after an unclean unmount", True))]
# R11 addendum 4: the spec's E-SHAPE (998af264 l.24, POSIX ERE = this re), matched whole against each raw entry (a joined
# continuation line never matches); G2: the class above is admitted only if every entry that contains the fixed string
# MCSD_TAG fullmatches MCSD_E and at least one such entry exists (G3: otherwise every such class stays new, a STOP)
MCSD_LABEL, MCSD_TAG = "G-SANDBOX-MCSD-APFS-PROPS", "managedcorespotlightd"
MCSD_E = re.compile(r"[0-9]{4}-[0-9]{2}-[0-9]{2} [0-9]{2}:[0-9]{2}:[0-9]{2}\.[0-9]+ E  kernel\[0:[0-9a-f]+\] "
                    r"\[com\.apple\.sandbox\.reporting:violation\] ([0-9]+ duplicate reports? for )?Sandbox: "
                    r"managedcorespotlightd\([0-9]+\) deny\([0-9]+\) iokit-get-properties "
                    r"iokit-class:AppleAPFS(Snapshot|Volume|Container|ContainerScheme|Media) "
                    r"property:(IOClassNameOverride|Ejectable|IOMediaIcon|Protocol Characteristics|Removable)")
READ_WARN = re.compile(r"incomplete|partial|missing|unable|cannot|could not|timed out|error:", re.I)
# R11 C4: the `log` tool's own invocation record, the real shape (R10 window A1 g/tboot.body, dd70ef82):
# 2026-12-12 01:18:41.927 Df log[1065:2847] [com.apple.log:] log run noninteractively, parent: 1064 (zsh), args: '/usr/bin/log' ...
# R11 (consultation H1): a compact-style entry: date, time, type, process[PID:TID] (the producer column; a kext logs as
# process kernel, e.g. L117's real disk-log body `Df kernel[0:2c7] (apfs) ...`)
COMPACT_RE = re.compile(r"^\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d+ +\S+ +(?P<proc>[^\s\[]+)\[\d+:[0-9a-fA-F]+\] ")
SELF_REC = re.compile(r"^\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d+ +Df +log\[\d+:[0-9a-fA-F]+\] \[com\.apple\.log:\] "
                      r"log run noninteractively, parent: [^,]*, args: (?P<args>'/usr/bin/log' 'show' .*)$")


def disklog(a):
    """the boot-scoped kernel disk log (guest boot epoch .. guest clock): a complete parseable read, no fault record,
    and (R5 F5) every class on the reviewed VM 102 list (DISK_REVIEWED; the reload class only with --hardstop yes);
    every raw line kept (L117 R5e rules)"""
    try:
        L = body(a.body)
        er = body(a.err) if a.err else []
    except OSError as e:
        return fail(f"disk-log body: {e}", a.out)
    rec = {"window": [a.since, a.gnow_epoch]}
    if not L or not L[0].startswith("Timestamp"):
        return fail("no compact log header: the disk-log read is not proven", a.out, rec)
    w = [x for x in er if READ_WARN.search(x)]
    if w:
        return fail(f"the disk-log read reported incompleteness: {w[:2]}", a.out, rec)
    ents, bad = [], []
    for n, x in enumerate(L[1:], 2):
        if DISK_ENTRY.match(x):
            ents.append(x)
        elif not re.match(r"^\d{4}-\d\d-\d\d ", x) and ents:
            ents[-1] += " | " + x.strip()
        else:
            bad.append(f"line {n}: {x[:160]}")
    rec.update(raw_lines=len(L) - 1, raw_sha256=hashlib.sha256("\n".join(L[1:]).encode()).hexdigest(), entries=len(ents))
    if bad:
        return fail(f"the disk-log body is not parseable: {bad[:3]}", a.out, rec)
    cls, faults = set(), []
    for e in ents:
        f = e.split()
        typ, msg = f[2], " ".join(f[4:])
        codes, s = [], msg
        for m in DISK_CODE.finditer(s.lower()):
            codes.append(s[m.start():m.end()])
        cls.add(f"{typ} {re.sub(r'[0-9]+', '#', msg)} [codes: {' '.join(codes)} ]")
        if typ.startswith("F") or DISK_FAULT.search(e):
            faults.append(e)
    cls = sorted(cls)
    dwrite(a.classes_out, "".join(c + "\n" for c in cls), "x")
    rec.update(classes=len(cls), faults=faults)
    # R5 F5: positive qualification of EVERY class (A1 included) against the reviewed VM 102 list; the APFS reload class
    # only when this boot follows a joined hard stop (--hardstop yes); anything else awaits a raw-disk review
    if a.hardstop not in ("yes", "no"):
        return fail(f"--hardstop must be yes or no (this boot's preceding stop), not {a.hardstop!r}", a.out, rec)
    rec["hardstop_before_boot"] = a.hardstop
    # R11 addendum 4 (spec 998af264 G2(b)/(c), G5): the entry check for the shared variable class, recorded every boot
    mc = [e for e in ents if MCSD_TAG in e]
    me = sum(1 for e in mc if MCSD_E.fullmatch(e))
    mok = bool(mc) and me == len(mc)
    mcls = [c for c in cls for rx, lab, hs in DISK_REVIEWED if lab == MCSD_LABEL and rx.fullmatch(c)]
    rec["mcsd"] = {"entries": len(mc), "eshape": me, "cshape_classes": len(mcls),
                   "admitted": "yes" if mok and mcls else "no"}
    rec["qualified"], rec["new_classes"] = {}, []
    for c in cls:
        hit = [lab for rx, lab, hs in DISK_REVIEWED if rx.fullmatch(c) and (not hs or a.hardstop == "yes")
               and (lab != MCSD_LABEL or mok)]
        if hit:
            rec["qualified"][c] = hit[0]
        else:
            rec["new_classes"].append(c)
    print(f"DISK LOG: all {len(L) - 1} raw lines (sha256 {rec['raw_sha256'][:16]}) follow; inspect every one before "
          f"crediting recovery or the next arm:")
    for x in L[1:]:
        print("  | " + x)
    if faults:
        return fail(f"{len(faults)} disk-fault record(s): {faults[:2]}", a.out, rec)
    if rec["new_classes"]:
        return fail(f"{len(rec['new_classes'])} disk-log class(es) outside the reviewed VM 102 list (hard stop before "
                    f"this boot: {a.hardstop}): a raw-disk review is needed; no boot-check terminal: "
                    f"{rec['new_classes'][:3]}", a.out, rec)
    rec["ok"] = True
    wjson(a.out, rec, "x")
    print(f"DISK LOG OK: {len(ents)} entries, {len(cls)} classes, no fault, new classes: {rec['new_classes'] or 0}")
    return 0


PEND_RE = re.compile(r"PENDING BOOT CHECK")
NOPEND_RE = re.compile(r"no hard-stop obligation is pending")
RID_RE = re.compile(r"restart-\d{8}T\d{6}Z-\d+")
BOOTUUID_RE = re.compile(r"bootuuid(?:=|\": \")([0-9A-Fa-f]{8}-(?:[0-9A-Fa-f]{4}-){3}[0-9A-Fa-f]{12})")
# R7 F2: the publisher's (l126-seq.sh pubpend) obligation entries that carry no restart ID
UNLINKED_RE = re.compile(r"prior obligation UNKNOWN|restart UNATTRIBUTED|UNJOINED controller call")


def pending(a):
    """R4 F5: the prior VM 102 hard-stop obligation, read from BOTH stand handoffs (the lane STAND-STATE and the uvg
    STAND-STATE): per file the last handoff line that either publishes a PENDING BOOT CHECK or states that no obligation
    is pending; both files must agree (decision and restart IDs), else the read fails closed"""
    per = {}
    for f in a.ss:
        try:
            with open(f, errors="replace") as fh:
                lines = fh.read().splitlines()
        except OSError as e:
            return fail(f"stand handoff {f} unreadable: {e}", a.out)
        last = None
        for x in lines:
            if PEND_RE.search(x) or NOPEND_RE.search(x):
                last = x
        if last is None:
            per[f] = {"pending": False, "rids": [], "boots": [], "line": None}
        else:
            # R5 F5 / R6 F3-F4: the prior boot identities the line names (the console read before each ACPI request),
            # in either form (bootuuid=X; the attached pre-read's JSON field "bootuuid": "X"), per file
            per[f] = {"pending": bool(PEND_RE.search(last)), "rids": sorted(set(RID_RE.findall(last))),
                      "boots": sorted({x.upper() for x in BOOTUUID_RE.findall(last)}), "line": last}
    # R6 F4: both files must agree on the decision, the restart IDs AND the prior boot identities
    dec = {(v["pending"], tuple(v["rids"]), tuple(v["boots"])) for v in per.values()}
    rec = {"files": per}
    # R7 F2: an obligation that names no restart ID (the publisher's UNKNOWN prior obligation, an UNATTRIBUTED restart,
    # an UNJOINED controller call) is a refusal in EITHER handoff (checked first), whatever other restart IDs the same
    # line names: only a later reconciliation line (a parser phrase) in both handoffs lets an S0 proceed
    unl = {k: sorted(set(UNLINKED_RE.findall(v["line"] or ""))) for k, v in per.items()}
    unl = {k: v for k, v in unl.items() if v}
    if unl:
        rec["unlinked"] = unl
        return fail(f"an inherited obligation that names no restart ID ({unl}): the coordinator reconciles both "
                    f"handoffs before any S0", a.out, rec)
    if len(per) != 2 or len(dec) != 1:
        return fail(f"the two stand handoffs disagree on the pending VM 102 boot check: "
                    f"{ {k: (v['pending'], v['rids'], v['boots']) for k, v in per.items()} }", a.out, rec)
    p, rids, pb = next(iter(dec))
    if p and not rids:
        return fail("a PENDING BOOT CHECK without a restart ID: the obligation cannot be linked", a.out, rec)
    rec.update(ok=True, pending=p, restart_ids=list(rids), prior_bootuuids=list(pb))
    wjson(a.out, rec, "x")
    print(f"PRIOR BOOT CHECK: {'PENDING for ' + ' '.join(rids) if p else 'none pending'} (both handoffs agree)")
    return 0


BOOTPASS_RE = re.compile(r"BOOT PASS arm=(A1|B1|A2|B2) bootuuid=[0-9A-F]{8}(-[0-9A-F]{4}){3}-[0-9A-F]{12} boot=[0-9]+ "
                         r"restart=restart-[0-9]{8}T[0-9]{6}Z-[0-9]+ call=[0-9]+ join=\S+ join_sha=[0-9a-f]{64} "
                         r"gstate_sha=[0-9a-f]{64} disklog_sha=[0-9a-f]{64} id_sha=[0-9a-f]{64} hardstop=(yes|no) "
                         r"prior=(none|restart-[0-9]{8}T[0-9]{6}Z-[0-9]+(,restart-[0-9]{8}T[0-9]{6}Z-[0-9]+)*) "
                         r"prior_boots=(none|[0-9A-F-]{36}(,[0-9A-F-]{36})*)")


def bootpass(a):
    """R5 F5: the ONE-line boot-check terminal of an arm (the only record bootok and the pending logic accept).  It is
    written only when the arm's restart join is complete with a RID-bound confirmed terminal, the boot is that call's
    successor (boot epoch >= the call epoch), the console/Finder/clock record passed, and the disk log passed with the
    hard-stop admission matching the joined restart (A1: the prior pending obligation read at S0)."""
    try:
        g, d = json.load(open(a.gstate)), json.load(open(a.disk))
        idr, c4 = json.load(open(a.id)), json.load(open(a.c4))
        J = body(a.join)
        pr = json.load(open(a.prior)) if a.prior else None
    except (OSError, ValueError, TypeError) as e:
        return fail(f"bootpass inputs: {e}")
    if g.get("ok") is not True or g.get("finder_session") is not True or not isinstance(g.get("boot"), int) \
            or not isinstance(g.get("guest_now"), int):
        return fail(f"the boot record {a.gstate} did not pass")
    if d.get("ok") is not True or d.get("new_classes") != [] or d.get("hardstop_before_boot") != a.hardstop:
        return fail(f"the disk log {a.disk} did not pass with hard stop {a.hardstop}")
    # R6 F4: one authenticated boot and one clock for every witness of the terminal: the gx id record (boot epoch and
    # session UUID over the pinned key), the console record (same boot), the disk-log window (that boot's epoch .. the
    # console record's guest clock) and the boot-wide C4 record (its own read of the same boot, from that epoch)
    if idr.get("ok") is not True or not isinstance(idr.get("boot_epoch"), int) or not isinstance(idr.get("boot_uuid"), str):
        return fail(f"the authenticated boot record {a.id} did not pass")
    be, bu = idr["boot_epoch"], idr["boot_uuid"].upper()
    if g.get("bootuuid") != bu or g["boot"] != be:
        return fail(f"the console record names boot {g.get('bootuuid')} at {g['boot']}, not the authenticated boot {bu} "
                    f"at {be}")
    w = d.get("window")
    if not (isinstance(w, list) and len(w) == 2 and isinstance(w[0], (int, float)) and isinstance(w[1], (int, float))
            and w[0] == be and w[1] == g["guest_now"]):
        return fail(f"the disk-log window {w} is not the authenticated boot's epoch {be} .. the console record's guest "
                    f"clock {g['guest_now']}")
    if c4.get("ok") is not True or c4.get("boot_epoch") != be or c4.get("boot_uuid") != bu \
            or c4.get("since_guest_epoch") != be:
        return fail(f"the boot-wide C4 record {a.c4} is not a passed read of the authenticated boot {bu} from its epoch {be}")
    if not J or J[-1] != "join result: complete (strict=1)":
        return fail(f"the join {a.join} has no final complete verdict [{J[-1] if J else ''}]")
    rid = [x[9:] for x in J if x.startswith("restart: ")]
    call = [x[12:] for x in J if x.startswith("call epoch: ")]
    term = [x for x in J if x.startswith("VM 102 terminal: ")]
    hsc = [x[11:] for x in J if x.startswith("hard-stop: ")]
    if len(rid) != 1 or len(call) != 1 or not call[0].isdigit() or len(term) != 1 or len(hsc) != 1 \
            or not term[0].startswith(f"VM 102 terminal: confirmed by the controller terminal line of {rid[0]} ["):
        return fail(f"the join {a.join}: no single RID, call epoch, class and RID-bound confirmed terminal")
    if g["boot"] < int(call[0]):
        return fail(f"the boot {g['bootuuid']} at {g['boot']} precedes the joined call at {call[0]}")
    if a.arm == "A1":
        want = "yes" if pr and pr.get("ok") is True and pr.get("pending") else "no"
    else:
        want = "yes" if hsc[0].startswith(("yes", "possible")) else "no"
    if a.hardstop != want:
        return fail(f"hard-stop admission {a.hardstop} does not match the joined restart / prior obligation ({want})")
    prior = ",".join(pr["restart_ids"]) if a.arm == "A1" and want == "yes" else "none"
    pboots = ",".join(pr.get("prior_bootuuids") or []) if a.arm == "A1" and want == "yes" else ""
    # R6 F4: the boot that discharges an inherited obligation is a new boot: never one of its pre-stop boots
    if pboots and bu in pboots.split(","):
        return fail(f"the A1 boot {bu} repeats an inherited pre-stop boot ({pboots}): not the boot after the hard stop")
    line = (f"BOOT PASS arm={a.arm} bootuuid={g['bootuuid']} boot={g['boot']} restart={rid[0]} call={call[0]} "
            f"join={a.join} join_sha={sha256(a.join)} gstate_sha={sha256(a.gstate)} disklog_sha={sha256(a.disk)} "
            f"id_sha={sha256(a.id)} hardstop={a.hardstop} prior={prior} prior_boots={pboots or 'none'}")
    if not BOOTPASS_RE.fullmatch(line):
        return fail(f"the terminal line is malformed: {line[:160]}")
    try:
        with open(a.out, "x") as f:
            f.write(line + "\n")
    except OSError as e:
        return fail(f"{a.out}: {e}")
    print(line)
    return 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("mode", choices=["arm", "ready", "score", "final", "tuple-pin", "tuple-check", "argv", "gid", "drv",
                                     "irqs", "tools", "logcount", "wsrep", "errclasses", "frame", "pngok", "gstate",
                                     "disklog", "pending", "bootpass", "dedge", "dset"])
    for o in ("armdir", "arm", "seq", "watchunit", "watchinv", "serialunit", "serialinv", "ctl", "panelstop", "seqstop",
              "watchlog", "out", "ad", "vmid", "pin", "dropin", "pkg", "body", "build", "mac", "epoch-out", "gfx", "map",
              "pat", "expect", "file", "pd", "gmode", "guser", "prevrec", "checked", "err", "baseline", "classes-out",
              "vmdir", "hook-vol", "hook-sha", "qdevctl", "qdevctl-sha", "vmjson", "against", "hardstop", "gstate",
              "disk", "join", "prior", "id", "c4", "idrec", "state", "lock", "self-pred", "proc"):
        ap.add_argument("--" + o)
    ap.add_argument("--rc-pin", action="append")
    for o in ("pid", "pstart", "qpid", "min", "max", "epoch0", "hostnow", "gnow-epoch", "boot-epoch", "prior-cutoff"):
        ap.add_argument("--" + o, type=int)
    ap.add_argument("--intid", type=int, default=INTID_EXP)
    ap.add_argument("--gnow", action="store_true")
    ap.add_argument("--strict", action="store_true")     # R11 logcount: every body line a compact entry (fail closed)
    ap.add_argument("--ss", action="append")
    ap.add_argument("--timeout", type=float, default=200.0)
    ap.add_argument("--since", type=float)
    ap.add_argument("--poll-s", type=float, default=POLL_S)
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
            "wsrep": wsrep, "errclasses": errclasses, "frame": frame, "pngok": pngok, "gstate": gstate,
            "disklog": disklog, "pending": pending, "bootpass": bootpass, "dedge": dedge, "dset": dset}[a.mode](a)


if __name__ == "__main__":
    sys.exit(main())
