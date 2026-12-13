#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Off-node tests of the power relay (pve/qdev_power_relay.py, powerdown policy keys).

  python3 tests/pve/test_power_relay.py

The relay runs as is (its CLI, in a subprocess) against DOUBLES scoped to this file:
- fake QEMU: serves one QMP client on the relay socket (greeting, qmp_capabilities, then the given events) and exits;
- fake v-aux keyboard function: a reader of the request FIFO /run/v-aux/keyboard-VMID.ctl (a temporary directory)
  that records the lines it gets; or no reader, or no FIFO.
The doubles model only the contract the relay relies on (QMP event lines; one line per POWERDOWN on the FIFO, never
blocking). They are NOT evidence for QEMU's POWERDOWN, the v-aux keyboard or macOS; the live gate on VM 102 is.
"""
import json, os, shutil, socket, stat, subprocess, sys, tempfile, threading, time, unittest

HERE = os.path.dirname(os.path.abspath(__file__))
RELAY = os.path.abspath(os.path.join(HERE, "..", "..", "pve", "qdev_power_relay.py"))
VMID = 9002

FAKE_QEMU = r'''
import json, os, socket, sys, time
sock, events, hold = sys.argv[1], json.loads(sys.argv[2]), float(sys.argv[3])
try:
    os.unlink(sock)
except FileNotFoundError:
    pass
srv = socket.socket(socket.AF_UNIX); srv.bind(sock); srv.listen(1); srv.settimeout(20)
c, _ = srv.accept()
f = c.makefile("rw", newline="\n")
f.write(json.dumps({"QMP": {"version": {"qemu": {"major": 11}}, "capabilities": []}}) + "\n"); f.flush()
cmd = json.loads(f.readline())
assert cmd["execute"] == "qmp_capabilities", cmd
f.write('{"return": {}}\n'); f.flush()
time.sleep(0.2)
for ev in events:
    name, data = ev if isinstance(ev, list) else (ev, None)
    obj = {"event": name, "timestamp": {"seconds": int(time.time()), "microseconds": 0}}
    if data is not None:
        obj["data"] = data
    f.write(json.dumps(obj) + "\n"); f.flush()
    time.sleep(0.15)
time.sleep(hold)
c.close(); srv.close(); os.unlink(sock)
'''


class Env:
    def __init__(self, t, conf=None):
        self.d = tempfile.mkdtemp(prefix="powerrelay-")
        t.addCleanup(shutil.rmtree, self.d, True)
        for sub in ("sock", "ctl", "conf"):
            os.mkdir(os.path.join(self.d, sub))
        self.sockdir, self.ctldir, self.confdir = (os.path.join(self.d, s) for s in ("sock", "ctl", "conf"))
        self.qemu_py = os.path.join(self.d, "fake_qemu.py")
        with open(self.qemu_py, "w") as f:
            f.write(FAKE_QEMU)
        self.sock = os.path.join(self.sockdir, f"power-relay-{VMID}.qmp")
        self.fifo = os.path.join(self.ctldir, f"keyboard-{VMID}.ctl")
        self.procs, self.lines, self.raw, self.reader_stop = [], [], b"", threading.Event()
        self.set_conf(conf if conf is not None else {"powerdown_policy": "keys"})
        t.addCleanup(self.close)

    def set_conf(self, extra):
        c = {"vmid": VMID, "devices": []}
        c.update(extra)
        with open(os.path.join(self.confdir, f"{VMID}.json"), "w") as f:
            json.dump(c, f)

    def keyboard(self):
        """The v-aux keyboard function's side: the FIFO and a reader that keeps it open, as be_keyboard does."""
        os.mkfifo(self.fifo, 0o600)
        fd = os.open(self.fifo, os.O_RDONLY | os.O_NONBLOCK)
        keep = os.open(self.fifo, os.O_WRONLY | os.O_NONBLOCK)   # no EOF between writers

        def body():
            buf = b""
            while not self.reader_stop.is_set():
                try:
                    chunk = os.read(fd, 4096)
                except BlockingIOError:
                    time.sleep(0.02)
                    continue
                buf += chunk
                self.raw += chunk          # every byte the FIFO carried (R2: "no FIFO bytes" is checked on this)
                while b"\n" in buf:
                    line, buf = buf.split(b"\n", 1)
                    self.lines.append(line.decode())
            os.close(fd); os.close(keep)
        th = threading.Thread(target=body, daemon=True)
        th.start()

    def qemu(self, events, hold=0.3):
        p = subprocess.Popen([sys.executable, "-I", self.qemu_py, self.sock, json.dumps(events), str(hold)])
        self.procs.append(p)
        for _ in range(100):
            if os.path.exists(self.sock):
                break
            time.sleep(0.02)
        return p

    def relay(self, once=True):
        p = subprocess.Popen([sys.executable, "-I", RELAY, str(VMID), *(["--once"] if once else []), "--poll-s", "0.1",
                              "--sock-dir", self.sockdir, "--ctl-dir", self.ctldir, "--conf-dir", self.confdir],
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        self.procs.append(p)
        return p

    def close(self):
        self.reader_stop.set()
        for p in self.procs:
            if p.poll() is None:
                p.kill()
            p.wait()


def finish(p, timeout=15):
    out, _ = p.communicate(timeout=timeout)
    return p.returncode, out


class PowerRelay(unittest.TestCase):
    def test_powerdown_presses_default_keys(self):
        e = Env(self)
        e.keyboard()
        q = e.qemu(["POWERDOWN"])
        rc, out = finish(e.relay())
        q.wait()
        self.assertEqual(rc, 0, out)
        time.sleep(0.2)
        self.assertEqual(e.lines, ["control+option+command+power 200"], out)
        self.assertEqual(e.raw, b"control+option+command+power 200\n", out)      # one record, nothing else
        # R2 (ruling 094011Z item 2): the writer reports the FIFO write, never a press
        self.assertIn('POWERDOWN -> queued: sent "control+option+command+power 200" to', out)
        self.assertNotIn("pressed control", out)

    def test_configured_keys_and_hold(self):
        e = Env(self, {"powerdown_policy": "keys", "powerdown_keys": "control+option+command+eject",
                       "powerdown_hold_ms": 500})
        e.keyboard()
        e.qemu(["POWERDOWN"])
        rc, out = finish(e.relay())
        time.sleep(0.2)
        self.assertEqual(e.lines, ["control+option+command+eject 500"], out)

    def test_each_powerdown_is_one_line_other_events_none(self):
        e = Env(self)
        e.keyboard()
        e.qemu(["RESUME", ["SHUTDOWN", {"guest": True, "reason": "guest-shutdown"}], "POWERDOWN", "STOP", "POWERDOWN"])
        rc, out = finish(e.relay())
        time.sleep(0.2)
        self.assertEqual(e.lines, ["control+option+command+power 200"] * 2, out)
        self.assertIn("SHUTDOWN reason=guest-shutdown guest=True", out)

    def test_no_fifo_nothing_pressed_relay_lives_on(self):
        e = Env(self)
        e.qemu(["POWERDOWN"])
        rc, out = finish(e.relay())
        self.assertEqual(rc, 0, out)
        self.assertIn("no v-aux keyboard function for this VM", out)
        self.assertFalse(os.path.exists(e.fifo), "the relay never creates the FIFO itself")

    def test_fifo_without_reader_does_not_block(self):
        e = Env(self)
        os.mkfifo(e.fifo, 0o600)
        e.qemu(["POWERDOWN"])
        t0 = time.monotonic()
        rc, out = finish(e.relay())
        self.assertLess(time.monotonic() - t0, 10)
        self.assertIn("nobody reads", out)

    def test_regular_file_in_place_of_fifo_untouched(self):
        e = Env(self)
        with open(e.fifo, "w") as f:
            f.write("x")
        e.qemu(["POWERDOWN"])
        rc, out = finish(e.relay())
        self.assertIn("is not a FIFO", out)
        with open(e.fifo) as f:
            self.assertEqual(f.read(), "x")

    def test_symlinked_fifo_refused(self):
        e = Env(self)
        real = os.path.join(e.d, "elsewhere.ctl")
        os.mkfifo(real, 0o600)
        os.symlink(real, e.fifo)
        e.qemu(["POWERDOWN"])
        rc, out = finish(e.relay())
        self.assertIn("is not a FIFO", out)

    def test_bad_keys_in_config_never_reach_the_fifo(self):
        # R2 (ruling 094011Z item 1): a trailing LF (the old '$' match let it through: two FIFO records, the first
        # pressed with v-aux's default hold), CR, a trailing/leading/double '+', and 121 characters are refused too
        for keys, hold in (("control+option+command+power\n", 200), ("control+option+command+power\r", 200),
                           ("control+option+command+power+", 200), ("+control", 200), ("control++power", 200),
                           ("x" * 121, 200),
                           ("control+power 0\nKEY_A", 200), ("control power", 200), ("", 200),
                           ("control+power", -1), ("control+power", 10001), ("control+power", "200"),
                           ("control+power", True), (["control"], 200)):
            with self.subTest(keys=keys, hold=hold):
                e = Env(self, {"powerdown_policy": "keys", "powerdown_keys": keys, "powerdown_hold_ms": hold})
                e.keyboard()
                e.qemu(["POWERDOWN"])
                rc, out = finish(e.relay())
                time.sleep(0.2)
                if keys == "":     # empty means the default combination
                    self.assertEqual(e.lines, [f"control+option+command+power {hold}"], out)
                    continue
                self.assertEqual(e.lines, [], out)
                self.assertEqual(e.raw, b"", out)                 # not one byte reached the FIFO
                self.assertIn("not a key combination", out)
                self.assertNotIn("queued", out)

    def test_policy_switched_off_while_running(self):
        e = Env(self)
        e.keyboard()
        e.set_conf({"powerdown_policy": "none"})
        e.qemu(["POWERDOWN"])
        rc, out = finish(e.relay())
        time.sleep(0.2)
        self.assertEqual(e.lines, [], out)
        self.assertIn("no longer keys", out)

    def test_policy_none_and_no_qemu_exits(self):
        e = Env(self, {"powerdown_policy": "none"})
        rc, out = finish(e.relay(once=False))
        self.assertEqual(rc, 0)
        self.assertIn("powerdown policy is not keys and no QEMU serves the relay socket: exiting", out)

    def test_next_qemu_served_after_restart(self):
        e = Env(self)
        e.keyboard()
        q1 = e.qemu(["POWERDOWN"], hold=0.1)
        r = e.relay(once=False)
        q1.wait()
        time.sleep(0.3)
        e.qemu(["POWERDOWN"], hold=0.1).wait()
        time.sleep(0.5)
        r.kill()
        out, _ = r.communicate()
        self.assertEqual(e.lines, ["control+option+command+power 200"] * 2, out)
        self.assertEqual(out.count("connected to QEMU"), 2, out)

    def test_never_touches_pves_own_socket(self):
        with open(RELAY) as f:
            src = f.read()
        self.assertNotIn("qemu-server", src.replace("/run/qemu-server/VMID.qmp is never", ""),
                         "the relay knows no path under PVE's qemu-server run directory")


UNIT_FILE = os.path.abspath(os.path.join(HERE, "..", "..", "pve", "qdev-host-power-relay@.service"))


def user_systemd() -> bool:
    try:
        r = subprocess.run(["systemctl", "--user", "is-system-running"], capture_output=True, text=True, timeout=10)
    except (OSError, subprocess.TimeoutExpired):
        return False
    return r.stdout.strip() in ("running", "degraded")


class UnitStartOrder(unittest.TestCase):
    """R2 (ruling 094011Z item 3): /run/qdev-host exists when the relay unit counts as started, so PVE's ordered start
    of an opted-in VM (Before=pve-guests.service) never reaches QEMU's socket bind without the directory."""

    def unit(self) -> dict:
        keys = {}
        with open(UNIT_FILE) as f:
            for line in f:
                line = line.strip()
                if line and not line.startswith(("#", "[")) and "=" in line:
                    k, v = line.split("=", 1)
                    keys.setdefault(k, []).append(v)
        return keys

    def test_unit_creates_the_socket_directory_before_it_counts_as_started(self):
        u = self.unit()
        self.assertEqual(u["Type"], ["simple"])
        self.assertEqual(u["Before"], ["pve-guests.service"])
        self.assertEqual(u["ExecStartPre"], ["/bin/mkdir -p -m 0755 /run/qdev-host"])
        self.assertEqual(len(u["ExecStart"]), 1)

    @unittest.skipUnless(user_systemd(), "no user systemd manager (the order is systemd's; checked where it runs)")
    def test_systemd_start_job_waits_for_execstartpre_not_for_the_main_process(self):
        """Empty-directory case under a real systemd (user manager, transient units, a temporary directory standing in
        for /run/qdev-host): the start job returns only after ExecStartPre's mkdir, even a slow one; a mkdir in the
        Type=simple main process (the filed head) is not there yet when the start job returns."""
        d = tempfile.mkdtemp(prefix="relay-order-")
        self.addCleanup(shutil.rmtree, d, True)
        pre, main = os.path.join(d, "pre", "qdev-host"), os.path.join(d, "main", "qdev-host")
        tag = f"{os.getpid()}-{int(time.time())}"
        for name, props, cmd in (
                (f"t-relay-pre-{tag}", ["-p", f"ExecStartPre=/bin/sh -c 'sleep 1; /bin/mkdir -p -m 0755 {pre}'"],
                 ["/bin/sleep", "3"]),
                (f"t-relay-main-{tag}", [], ["/bin/sh", "-c", f"sleep 1; /bin/mkdir -p -m 0755 {main}; sleep 2"])):
            r = subprocess.run(["systemd-run", "--user", "--quiet", "--collect", f"--unit={name}", "-p", "Type=simple",
                                *props, *cmd], capture_output=True, text=True, timeout=30)
            self.assertEqual(r.returncode, 0, r.stderr)
            # the start job has returned: the unit counts as started
            if name.startswith("t-relay-pre"):
                self.assertTrue(os.path.isdir(pre), "ExecStartPre's directory exists when the start job returns")
            else:
                self.assertFalse(os.path.isdir(main), "the main process's mkdir is still pending (the race)")


if __name__ == "__main__":
    unittest.main(verbosity=2)
