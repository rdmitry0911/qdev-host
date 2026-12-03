#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Off-node tests of the monitor binding commands of qdevctl (UD-2 D1): display-attach, display-detach,
display-status and the VM-to-VM display-move protocol (detach A, confirm, attach B, re-attach A if B refuses).

  python3 tests/pve/test_display_move.py

qdev_pve and qdevctl run as is. Each VM's device process is a DOUBLE scoped to this file: a thread serving its
--control socket with the "kms ..." verb grammar of kms-bind.c (and, in the K-core variant, "core kms ..."), and a
per-card DRM master registry shared by all doubles: an attach while another process holds the card is refused as
drmSetMaster's EBUSY is.  So a move that attached before the detach completed would fail here.  The semantic KMS
cases are native (tools/kms-attach-test.c); these doubles are NOT evidence for DRM, qdev-host or PVE.
"""
import importlib.machinery, importlib.util, json, os, shutil, socket, sys, tempfile, threading, unittest
from contextlib import redirect_stdout
from io import StringIO
from pathlib import Path

HERE = os.path.dirname(os.path.abspath(__file__))
PVE = os.path.abspath(os.path.join(HERE, "..", "..", "pve"))
SPEC = "/dev/dri/card7:DP-1"
CALLS = []                      # (vmid, line) in the order the doubles received them
MASTERS = {}                    # card path -> the double that is DRM master
LOCK = threading.Lock()


class FakeDevice:
    def __init__(self, vmid, path, core=False):
        self.vmid, self.path, self.core = vmid, str(path), core
        self.attached, self.opts = None, ""
        self.refuse_attach = None            # an "err ..." reply for every attach
        Path(path).parent.mkdir(parents=True, exist_ok=True)
        self.srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.srv.bind(self.path); self.srv.listen(8); self.srv.settimeout(0.2)
        self.stop = False
        self.t = threading.Thread(target=self.serve, daemon=True); self.t.start()

    def close(self):
        self.stop = True; self.t.join(2); self.srv.close()

    def serve(self):
        while not self.stop:
            try:
                c, _ = self.srv.accept()
            except socket.timeout:
                continue
            with c:
                buf = b""
                while b"\n" not in buf:
                    d = c.recv(4096)
                    if not d:
                        break
                    buf += d
                line = buf.decode().strip()
                c.sendall((self.reply(line) + "\n").encode())

    def reply(self, line):
        with LOCK:
            CALLS.append((self.vmid, line))
            w = line.split()
            if w[:1] == ["core"]:
                if not self.core:
                    return "err unknown command (screendump FILE | frame | ... | backend)"
                w = w[1:]
            if w[:1] != ["kms"]:
                return "err unknown command"
            w = w[1:]
            if w == ["status"]:
                if not self.attached:
                    return "ok detached gen=0 attaches=0 detaches=0"
                o = self.opts.split()
                return (f"ok attached {self.attached} status=connected mode=64x48@60 exact=1 path=copy zc=addfb2:EINVAL "
                        f"follow={int('follow' in o)} copy={int('copy' in o)} take_console={int('take-console' in o)} "
                        f"flips=0 gen=1 attaches=1 detaches=0")
            if w[:1] == ["attach"] and len(w) >= 2:
                if self.attached:
                    return f"err already attached to {self.attached} (detach first)"
                if self.refuse_attach:
                    return self.refuse_attach
                card = w[1].split(":")[0]
                holder = MASTERS.get(card)
                if holder is not None and holder is not self:
                    return f"err drmSetMaster {card}: Device or resource busy (another DRM master holds the device?)"
                MASTERS[card] = self
                self.attached, self.opts = w[1], " ".join(w[2:])
                return f"ok attached {w[1].split('/')[-1]} 64x48@60 exact copy"
            if w == ["detach"]:
                if not self.attached:
                    return "err not attached"
                MASTERS.pop(self.attached.split(":")[0], None)
                spec, self.attached, self.opts = self.attached, None, ""
                return f"ok detached {spec.split('/')[-1]}"
            return "err usage"


def load(name, path):
    loader = importlib.machinery.SourceFileLoader(name, path)
    spec = importlib.util.spec_from_loader(name, loader)
    mod = importlib.util.module_from_spec(spec)
    loader.exec_module(mod)
    return mod


class Node:
    def __init__(self, t, core=False):
        base = tempfile.gettempdir()
        self.d = Path(tempfile.mkdtemp(prefix="dm-", dir=base if len(base) < 60 else "/tmp"))
        t.addCleanup(shutil.rmtree, self.d, True)
        sys.path.insert(0, PVE)
        t.addCleanup(lambda: sys.path.remove(PVE))
        for m in ("qdev_pve", "qdev_tb", "qdevctl"):
            sys.modules.pop(m, None)
        self.Q = load("qdev_pve", os.path.join(PVE, "qdev_pve.py")); sys.modules["qdev_pve"] = self.Q
        self.Q.CONF_DIR = self.d / "etc"; self.Q.RUN_DIR = self.d / "run"; self.Q.PLUGIN_DIR = self.d / "plugins"
        self.Q.PLUGIN_DIR.mkdir()
        (self.Q.PLUGIN_DIR / "uniq-vgpu.so").write_text("")
        self.ctl = load("qdevctl", os.path.join(PVE, "qdevctl"))
        self.dev = {}
        for vmid in (145, 103):
            self.Q.save_conf({"vmid": vmid, "port_addr": "0x08", "previous_hookscript": None,
                              "devices": [{"id": "pvg0", "plugin": "uniq-vgpu", "args": "", "bus": "pcie.0",
                                           "display": True, "kms": None, "persistent": False, "extra": []}]})
            self.dev[vmid] = FakeDevice(vmid, self.Q.device_control(vmid, "pvg0"), core=core)
            t.addCleanup(self.dev[vmid].close)
        CALLS.clear(); MASTERS.clear()

    def conf_kms(self, vmid):
        d = json.loads((self.Q.CONF_DIR / f"{vmid}.json").read_text())["devices"][0]
        return d.get("kms"), d.get("kms_copy")

    def cli(self, *argv):
        old = sys.argv
        sys.argv = ["qdevctl"] + [str(a) for a in argv]
        out = StringIO()
        try:
            with redirect_stdout(out):
                rc = self.ctl.main()
        finally:
            sys.argv = old
        return rc, out.getvalue()


def kms_calls():
    return [(v, l) for v, l in CALLS if "status" not in l]


class DisplayMove(unittest.TestCase):
    def test_attach_detach_persist(self):
        n = Node(self)
        rc, out = n.cli("display-attach", 145, SPEC, "--copy", "--follow")
        self.assertEqual(rc, 0, out)
        self.assertEqual(kms_calls(), [(145, f"kms attach {SPEC} copy follow")])
        self.assertEqual(n.conf_kms(145), (SPEC, True))
        args = n.Q.build_args(145, n.Q.find_device(n.Q.load_conf(145), "pvg0"))
        self.assertIn("--kms", args); self.assertEqual(args[args.index("--kms") + 1], SPEC); self.assertIn("--kms-copy", args)
        rc, out = n.cli("display-detach", 145)
        self.assertEqual(rc, 0, out)
        self.assertEqual(n.conf_kms(145), (None, False))
        self.assertNotIn("--kms", n.Q.build_args(145, n.Q.find_device(n.Q.load_conf(145), "pvg0")))

    def test_move_order_and_persist(self):
        n = Node(self)
        n.cli("display-attach", 145, SPEC, "--follow")
        CALLS.clear()
        rc, out = n.cli("display-move", 145, 103)
        self.assertEqual(rc, 0, out)
        # A is detached (and its master dropped) before B attaches; B inherits A's options
        self.assertEqual(kms_calls(), [(145, "kms detach"), (103, f"kms attach {SPEC} follow")], CALLS)
        self.assertIsNone(n.dev[145].attached); self.assertEqual(n.dev[103].attached, SPEC)
        self.assertEqual(n.conf_kms(145)[0], None); self.assertEqual(n.conf_kms(103)[0], SPEC)

    def test_attach_before_detach_is_refused_by_the_master_rule(self):
        n = Node(self)                       # the double's per-card master: the order above is load-bearing
        n.cli("display-attach", 145, SPEC)
        err = StringIO(); old = sys.stderr; sys.stderr = err
        try:
            rc, _ = n.cli("display-attach", 103, SPEC, "--no-persist")
        finally:
            sys.stderr = old
        self.assertEqual(rc, 1)
        self.assertIn("Device or resource busy", err.getvalue())
        self.assertIsNone(n.dev[103].attached); self.assertEqual(n.dev[145].attached, SPEC)

    def test_move_refused_rolls_back(self):
        n = Node(self)
        n.cli("display-attach", 145, SPEC, "--copy")
        n.dev[103].refuse_attach = "err the host console (tty1) is on fb0 of card7: take-console overrides"
        CALLS.clear()
        rc, _ = n.cli("display-move", 145, 103)
        self.assertEqual(rc, 1)
        # B gets A's options (copy); B's refusal re-attaches A with its own options
        self.assertEqual(kms_calls(), [(145, "kms detach"), (103, f"kms attach {SPEC} copy no-follow"),
                                       (145, f"kms attach {SPEC} copy no-follow")], CALLS)
        self.assertEqual(n.dev[145].attached, SPEC)
        self.assertEqual(n.conf_kms(145), (SPEC, True)); self.assertEqual(n.conf_kms(103)[0], None)

    def test_move_refused_and_rollback_refused(self):
        n = Node(self)
        n.cli("display-attach", 145, SPEC)
        n.dev[103].refuse_attach = "err card7:DP-1 is disconnected"
        n.dev[145].refuse_attach = "err card7:DP-1 is disconnected"
        err = StringIO(); old = sys.stderr; sys.stderr = err
        try:
            rc, _ = n.cli("display-move", 145, 103)
        finally:
            sys.stderr = old
        self.assertEqual(rc, 1)
        self.assertIn("no VM drives", err.getvalue())
        self.assertEqual(n.conf_kms(145)[0], SPEC)      # the saved owner is unchanged: a cold start takes it back

    def test_move_preconditions(self):
        n = Node(self)
        rc, _ = n.cli("display-move", 145, 103)          # A drives nothing: no detach is issued
        self.assertEqual(rc, 1); self.assertEqual(kms_calls(), [])
        n.cli("display-attach", 145, SPEC)
        n.dev[103].attached = "/dev/dri/card9:HDMI-A-1"  # B already drives a monitor: nothing is detached
        CALLS.clear()
        rc, _ = n.cli("display-move", 145, 103)
        self.assertEqual(rc, 1); self.assertEqual(kms_calls(), []); self.assertEqual(n.dev[145].attached, SPEC)

    def test_kcore_passthrough_prefix(self):
        n = Node(self, core=True)
        n.cli("display-attach", 145, SPEC)
        n.cli("display-move", 145, 103, "--take-console")
        self.assertTrue(all(l.startswith("core kms ") for _, l in CALLS), CALLS)
        self.assertEqual([l for _, l in kms_calls()], [f"core kms attach {SPEC} no-follow", "core kms detach",
                                                       f"core kms attach {SPEC} no-follow take-console"])

    def test_status(self):
        n = Node(self)
        n.cli("display-attach", 145, SPEC, "--follow")
        rc, out = n.cli("display-status", 145)
        st = json.loads(out)
        self.assertTrue(st["attached"]); self.assertEqual(st["spec"], SPEC); self.assertEqual(st["follow"], "1")
        self.assertEqual(st["via"], "kms"); self.assertEqual(st["path"], "copy")


if __name__ == "__main__":
    unittest.main(verbosity=2)
