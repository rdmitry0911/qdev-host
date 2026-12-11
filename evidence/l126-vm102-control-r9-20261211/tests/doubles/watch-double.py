#!/usr/bin/python3 -I
"""L126 R3 offline harness: a DOUBLE of intx-watch.py (apple-virgl main scripts/stand/intx-watch, 06d5d2b5) with its
watch.log line shapes (intx-watch.py:471 start, :538 hb, :329/:439 snapshot order: trigger.txt first, then TRIGGERED
and the marker line).  The hb values come from the stand-in's control socket (stats verb); vgic bits from
$DBL_ST/vgic (default 0001000: E=1); $DBL_ST/watch.fire makes it fire (T2-vgic-level-stuck).  NOT intx-watch evidence.
R6: the SIGTERM/SIGINT handlers of intx-watch.py:568-569 (sys.exit at once, inside a snapshot too); $DBL_ST/watch.fired
is a harness synchronisation marker, not part of the watcher's output.  R7: the real order (TRIGGER log line before
trigger.txt; TRIGGERED opened before written; "snapshot done in" last) and two window-widening hooks."""
import argparse
import os
import signal
import socket
import sys
import time

signal.signal(signal.SIGTERM, lambda *_: sys.exit(143))
signal.signal(signal.SIGINT, lambda *_: sys.exit(130))
ST = os.environ["DBL_ST"]
ap = argparse.ArgumentParser()
ap.add_argument("--vmid", type=int, required=True)
ap.add_argument("--out", required=True)
ap.add_argument("--marker")
a = ap.parse_args()
os.makedirs(a.out, exist_ok=True)
logf = open(os.path.join(a.out, "watch.log"), "a", buffering=1)


def iso():
    return time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())


def log(m):
    logf.write(f"{iso()} {m}\n")


def rd(n, d=""):
    try:
        with open(os.path.join(ST, n)) as f:
            return f.read().strip()
    except OSError:
        return d


def stats():
    try:
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
            s.settimeout(2)
            s.connect(os.environ["DBL_C102"])
            s.sendall(b"stats\n")
            b = s.recv(8192).decode()
        return dict(x.split("=", 1) for x in b.split() if "=" in x)
    except OSError:
        return None


qp = rd("qemu.pid")
qdp = rd("units/qdev-host-device@102-gpu0r").split()[-1]
log(f"start vm={a.vmid} qemu_pid={qp} qdev_host_pid={qdp} unit=qdev-host-device@{a.vmid}-gpu0r intid=37 "
    f"(derived: -device gpu0r on pcie.0 slot 2) plugin=? window=3.0s guest=off dry_run=0")
hb_s = float(os.environ.get("DBL_HB_S", "1"))
while True:
    if not os.path.isdir(f"/proc/{qdp}"):
        log("exit without trigger: the qdev-host instance changed or stopped")
        break
    if os.path.exists(os.path.join(ST, "watch.fire")):
        # R7 fidelity (intx-watch.py:329-331): the flushed TRIGGER log line FIRST, then trigger.txt; TRIGGERED is opened
        # ("w") before its line is written (:105/:439); then the marker line and the "snapshot done in" log line.
        # Window hooks (default 0): watch.logonly_s between the log line and trigger.txt; watch.termgap_s between
        # TRIGGERED's open and its write.  watch.fired (harness marker) follows the log line.
        t0 = time.time()
        log("TRIGGER T2-vgic-level-stuck: INTID 37 L or A set (double)")
        with open(os.path.join(ST, "watch.fired"), "w") as f:
            f.write(f"{iso()}\n")
        time.sleep(float(rd("watch.logonly_s", "0")))
        with open(os.path.join(a.out, "trigger.txt"), "w") as f:
            f.write(f"{iso()} T2-vgic-level-stuck\nINTID 37 L or A set (double)\nqemu_pid={qp} qdev_host_pid={qdp}\n")
        time.sleep(float(rd("watch.snapshot_s", "2")))
        line = f"{iso()} INTX-WATCH TRIGGERED vm={a.vmid} T2-vgic-level-stuck hint=double snapshot={os.path.abspath(a.out)}"
        with open(os.path.join(a.out, "TRIGGERED"), "w") as f:
            f.flush()
            time.sleep(float(rd("watch.termgap_s", "0")))
            f.write(line + "\n")
        if a.marker:
            with open(a.marker, "a") as f:
                f.write(line + "\n")
        log(f"snapshot done in {time.time() - t0:.1f} s: double")
        break
    kv = stats()
    jl = 0
    try:
        with open(os.path.join(ST, f"journal-{qdp}.txt")) as f:
            jl = sum(1 for _ in f)
    except OSError:
        pass
    vg = rd("vgic", "0001000")
    log(f"hb irqs={kv.get('irqs') if kv else '?'} dropped={kv.get('irqs_dropped') if kv else '?'} "
        f"intx_fail_total={kv.get('intx_fail_total', 'absent') if kv else '?'} "
        f"intx_fail_open={kv.get('intx_fail_open', 'absent') if kv else '?'} "
        f"vgic={vg} last_intx=None journal_lines={jl} guest=off")
    time.sleep(hb_s)
