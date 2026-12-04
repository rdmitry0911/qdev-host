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

r3 (ruling 20261203T115254Z items 1 and 5): the double speaks the r3 grammar (gen=N pins, "ok detached-degraded",
canonical specs, size_owner); it can lose a reply after or instead of acting, answer a bare "ok", or report an older
device's card-only spec.  Cases: the strict policy saved and replayed by build_args (older configs stay legacy), an
explicit device ID that takes no monitor, legacy input refused before any mutation, a delivered refusal, both lost
replies reconciled, a malformed reply, pinned generations, the B-first config transition on a save refusal and a
private temporary file.
"""
import importlib.machinery, importlib.util, json, os, shutil, socket, sys, tempfile, threading, unittest
from contextlib import contextmanager, redirect_stdout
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
        self.attached, self.opts, self.gen = None, "", 0
        self.refuse_attach = None            # an "err ..." reply for every attach
        self.lose = {}                       # verb -> "done" (act, then close without a reply) | "notdone" | "bare-ok"
        self.degraded = False                # detach answers "ok detached-degraded ..."
        self.legacy = False                  # the live binding's admission policy
        self.next_op, self.op, self.op_state, self.op_result = 0, 0, "empty", ""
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
                while True:
                    d = c.recv(4096)
                    if not d:
                        break
                    buf += d
                    if b"\n" not in buf:
                        continue
                    raw, buf = buf.split(b"\n", 1)
                    r = self.reply(raw.decode().strip())
                    if r is None:
                        break
                    c.sendall((r + "\n").encode())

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
                    return f"ok detached gen={self.gen} attaches=0 detaches=0"
                o = self.opts.split()
                return (f"ok attached {self.attached} status=connected mode=64x48@60 exact=1 path=copy zc=addfb2:EINVAL "
                        f"setup=none follow={int('follow' in o)} size_owner={int('follow' in o)} copy={int('copy' in o)} "
                        f"take_console={int('take-console' in o)} legacy={int(self.legacy)} flips=0 gen={self.gen} attaches=1 detaches=0")
            if w == ["op", "reserve"]:
                self.next_op += 1
                self.op, self.op_state, self.op_result = self.next_op, "reserved", ""
                return f"ok op {self.op}"
            if len(w) == 3 and w[:2] == ["op", "cancel"]:
                if w[2] != str(self.op) or self.op_state == "empty":
                    return "err op unknown"
                if self.op_state == "done":
                    return "ok op result " + self.op_result
                self.op_state = "cancelled"
                return "ok op cancelled"
            verb = w[0] if w else ""
            pins = [x for x in w[1:] if x.startswith("gen=")]
            ops = [x for x in w[1:] if x.startswith("op=")]
            tagged = bool(ops)
            if tagged and (ops != [f"op={self.op}"] or self.op_state != "reserved"):
                return "err op stale"
            def finish(result):
                if tagged:
                    self.op_state, self.op_result = "done", result
                return result
            if pins and int(pins[0][4:]) != self.gen:
                return finish(f"err stale: the binding is at gen={self.gen}, not {pins[0][4:]} (read kms status again)")
            args = [x for x in w if not x.startswith(("gen=", "op="))]
            mode = self.lose.pop(verb, None)
            if mode == "notdone":
                return None
            if verb == "attach" and len(args) >= 2:
                if self.attached:
                    return finish(f"err already attached to {self.attached} (detach first)")
                if self.refuse_attach:
                    return finish(self.refuse_attach)
                card = args[1].split(":")[0]
                holder = MASTERS.get(card)
                if holder is not None and holder is not self:
                    return finish(f"err drmSetMaster {card}: Device or resource busy (another DRM master holds the device?)")
                MASTERS[card] = self
                self.attached, self.opts = args[1], " ".join(args[2:])
                self.gen += 1
                r = f"ok attached {args[1].split('/')[-1]} 64x48@60 exact copy"
                if "follow" in args[2:]:
                    r += " follow 64x48@60.000 queued"
            elif args == ["detach"]:
                if not self.attached:
                    return finish("err not attached")
                MASTERS.pop(self.attached.split(":")[0], None)
                spec, self.attached, self.opts = self.attached, None, ""
                self.gen += 1
                r = (f"ok detached-degraded {spec.split('/')[-1]} restore refused: cursor=0 crtc=EACCES dpms=0 "
                     "(master dropped, the card is free)"
                     if self.degraded else f"ok detached {spec.split('/')[-1]}")
            else:
                return finish("err usage")
            finish(r)
            if mode == "done":
                return None
            if mode == "bare-ok":
                return "ok"
            return r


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

    def conf_policy(self, vmid):
        return json.loads((self.Q.CONF_DIR / f"{vmid}.json").read_text())["devices"][0].get("kms_policy")

    def cli_err(self, *argv):
        err = StringIO(); old = sys.stderr; sys.stderr = err
        try:
            rc, out = self.cli(*argv)
        finally:
            sys.stderr = old
        return rc, out, err.getvalue()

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
    # These assertions concern mutation ordering; reserve/cancel are tested separately.
    return [(v, " ".join(w for w in l.split() if not w.startswith("op="))) for v, l in CALLS
            if " attach " in " " + l + " " or " detach " in " " + l + " "]


class DisplayMove(unittest.TestCase):
    def test_attach_detach_persist(self):
        n = Node(self)
        rc, out = n.cli("display-attach", 145, SPEC, "--copy", "--follow")
        self.assertEqual(rc, 0, out)
        self.assertEqual(kms_calls(), [(145, f"kms attach {SPEC} copy follow")])
        self.assertEqual(n.conf_kms(145), (SPEC, True))
        self.assertEqual(n.conf_policy(145), "strict,follow")
        args = n.Q.build_args(145, n.Q.find_device(n.Q.load_conf(145), "pvg0"))
        self.assertIn("--kms", args); self.assertEqual(args[args.index("--kms") + 1], SPEC); self.assertIn("--kms-copy", args)
        self.assertEqual(args[args.index("--kms-policy") + 1], "strict,follow")
        rc, out = n.cli("display-detach", 145)
        self.assertEqual(rc, 0, out)
        self.assertEqual(n.conf_kms(145), (None, False)); self.assertIsNone(n.conf_policy(145))
        self.assertNotIn("--kms", n.Q.build_args(145, n.Q.find_device(n.Q.load_conf(145), "pvg0")))

    def test_move_order_and_persist(self):
        n = Node(self)
        n.cli("display-attach", 145, SPEC, "--follow")
        CALLS.clear()
        rc, out = n.cli("display-move", 145, 103)
        self.assertEqual(rc, 0, out)
        # A is detached (and its master dropped) before B attaches; B inherits A's options
        self.assertEqual(kms_calls(), [(145, "kms detach gen=1"), (103, f"kms attach {SPEC} follow gen=0")], CALLS)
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
        self.assertEqual(kms_calls(), [(145, "kms detach gen=1"), (103, f"kms attach {SPEC} copy no-follow gen=0"),
                                       (145, f"kms attach {SPEC} copy no-follow gen=2")], CALLS)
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
        self.assertIn("ownership of /dev/dri/card7:DP-1 is UNKNOWN", err.getvalue())
        self.assertNotIn("no VM drives", err.getvalue())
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
        self.assertEqual([l for _, l in kms_calls()], [f"core kms attach {SPEC} no-follow", "core kms detach gen=1",
                                                       f"core kms attach {SPEC} no-follow take-console gen=0"])

    def test_status(self):
        n = Node(self)
        n.cli("display-attach", 145, SPEC, "--follow")
        rc, out = n.cli("display-status", 145)
        st = json.loads(out)
        self.assertTrue(st["attached"]); self.assertEqual(st["spec"], SPEC); self.assertEqual(st["follow"], "1")
        self.assertEqual(st["via"], "kms"); self.assertEqual(st["path"], "copy")


class DisplayMoveR3(unittest.TestCase):
    """W7H r3: ruling 20261203T115254Z items 1 (persistence) and 5 (move)."""

    def test_strict_policy_saved_and_replayed(self):
        n = Node(self)
        rc, out = n.cli("display-attach", 145, SPEC, "--take-console")
        self.assertEqual(rc, 0, out)
        self.assertEqual(n.conf_policy(145), "strict,no-follow,take-console")
        args = n.Q.build_args(145, n.Q.find_device(n.Q.load_conf(145), "pvg0"))
        self.assertEqual(args[args.index("--kms") + 1:args.index("--kms") + 2], [SPEC])
        self.assertEqual(args[args.index("--kms-policy") + 1], "strict,no-follow,take-console")
        self.assertNotIn("--kms-copy", args)

    def test_older_config_stays_legacy(self):
        n = Node(self)
        conf = n.Q.load_conf(103); conf["devices"][0]["kms"] = "/dev/dri/card7"   # an older saved start-time --kms
        n.Q.save_conf(conf)
        args = n.Q.build_args(103, n.Q.find_device(n.Q.load_conf(103), "pvg0"))
        self.assertEqual(args[args.index("--kms") + 1], "/dev/dri/card7")
        self.assertNotIn("--kms-policy", args)

    def test_explicit_id_must_take_a_monitor(self):
        n = Node(self)
        conf = n.Q.load_conf(145)
        conf["devices"].append({"id": "net0", "plugin": "tb-net", "args": "virtio,bridge=vmbr0", "bus": "pcie.0",
                                "display": False, "kms": None, "persistent": False, "extra": []})
        n.Q.save_conf(conf)
        rc, _, err = n.cli_err("display-attach", 145, SPEC, "--id", "net0")
        self.assertEqual(rc, 1); self.assertIn("takes no monitor", err); self.assertEqual(kms_calls(), [])
        n.cli("display-attach", 103, SPEC)
        CALLS.clear()
        rc, _, err = n.cli_err("display-move", 103, 145, "--dst-id", "net0")
        self.assertEqual(rc, 1); self.assertIn("takes no monitor", err); self.assertEqual(kms_calls(), [])

    def test_legacy_card_only_source_refused_before_mutation(self):
        n = Node(self)
        n.dev[145].attached = "/dev/dri/card7"           # an older device process: a card-only start-time --kms
        MASTERS["/dev/dri/card7"] = n.dev[145]
        rc, _, err = n.cli_err("display-move", 145, 103)
        self.assertEqual(rc, 1); self.assertIn("not a /dev/dri/cardN:CONNECTOR", err)
        self.assertEqual(kms_calls(), []); self.assertEqual(n.dev[145].attached, "/dev/dri/card7")

    def test_legacy_canonical_source_refused_before_mutation(self):
        n = Node(self)
        n.cli("display-attach", 145, SPEC)
        n.dev[145].legacy = True
        n.dev[103].refuse_attach = "err destination refused"
        CALLS.clear()
        rc, _, err = n.cli_err("display-move", 145, 103)
        self.assertEqual(rc, 1); self.assertIn("legacy", err)
        self.assertEqual(kms_calls(), []); self.assertEqual(n.dev[145].attached, SPEC)
        self.assertIsNone(n.dev[103].attached)

    def test_source_detach_reply_lost_after_detaching(self):
        n = Node(self)
        n.cli("display-attach", 145, SPEC)
        n.dev[145].lose["detach"] = "done"
        CALLS.clear()
        rc, out = n.cli("display-move", 145, 103)
        self.assertEqual(rc, 0, out); self.assertTrue(any("kms op cancel " in line for _, line in CALLS))
        self.assertIsNone(n.dev[145].attached); self.assertEqual(n.dev[103].attached, SPEC)
        self.assertEqual(n.conf_kms(103)[0], SPEC); self.assertIsNone(n.conf_kms(145)[0])

    def test_source_detach_reply_lost_without_detaching(self):
        n = Node(self)
        n.cli("display-attach", 145, SPEC)
        n.dev[145].lose["detach"] = "notdone"
        CALLS.clear()
        rc, _, err = n.cli_err("display-move", 145, 103)
        self.assertEqual(rc, 1); self.assertIn("cancelled before execution", err)
        self.assertEqual(n.dev[145].attached, SPEC); self.assertIsNone(n.dev[103].attached)
        self.assertNotIn((103, f"kms attach {SPEC} no-follow gen=0"), CALLS)
        self.assertEqual(n.conf_kms(145)[0], SPEC)

    def test_dest_attach_reply_lost_after_attaching(self):
        n = Node(self)
        n.cli("display-attach", 145, SPEC)
        n.dev[103].lose["attach"] = "done"
        CALLS.clear()
        rc, out = n.cli("display-move", 145, 103)
        self.assertEqual(rc, 0, out); self.assertTrue(any(v == 103 and "kms op cancel " in line for v, line in CALLS))
        self.assertEqual(n.dev[103].attached, SPEC); self.assertIsNone(n.dev[145].attached)
        self.assertEqual(n.conf_kms(103)[0], SPEC); self.assertIsNone(n.conf_kms(145)[0])

    def test_dest_attach_reply_lost_without_attaching_rolls_back(self):
        n = Node(self)
        n.cli("display-attach", 145, SPEC)
        n.dev[103].lose["attach"] = "notdone"
        rc, _, err = n.cli_err("display-move", 145, 103)
        self.assertEqual(rc, 1); self.assertIn("rolled back", err)
        self.assertEqual(n.dev[145].attached, SPEC); self.assertIsNone(n.dev[103].attached)
        self.assertEqual(n.conf_kms(145)[0], SPEC); self.assertIsNone(n.conf_kms(103)[0])

    def test_bare_ok_is_not_success(self):
        n = Node(self)
        n.cli("display-attach", 145, SPEC)
        n.dev[103].lose["attach"] = "bare-ok"            # acted, but the reply does not say what
        CALLS.clear()
        rc, out = n.cli("display-move", 145, 103)
        self.assertEqual(rc, 0, out); self.assertTrue(any(v == 103 and "kms op cancel " in line for v, line in CALLS))
        self.assertEqual(n.dev[103].attached, SPEC)
        n2 = Node(self)
        n2.dev[145].lose["attach"] = "bare-ok"
        rc, _, err = n2.cli_err("display-attach", 145, SPEC)
        self.assertEqual(rc, 1); self.assertIn("unexpected reply", err)
        self.assertIsNone(n2.conf_kms(145)[0])           # an unknown outcome is not saved

    def test_delivered_refusal_and_stale_generation(self):
        n = Node(self)
        n.cli("display-attach", 145, SPEC)
        n.dev[145].gen = 7                               # another caller changed the binding after our status read
        orig = n.Q._admit_status
        @contextmanager
        def racing(cp, prefix):
            with orig(cp, prefix) as (st, peer):
                if str(cp).find("145") >= 0 and st["attached"]:
                    n.dev[145].gen += 1
                yield st, peer
        n.Q._admit_status = racing
        rc, _, err = n.cli_err("display-move", 145, 103)
        self.assertEqual(rc, 1); self.assertIn("stale", err); self.assertIn("nothing was changed", err)
        self.assertEqual(n.dev[145].attached, SPEC); self.assertIsNone(n.dev[103].attached)

    def test_degraded_detach_is_released(self):
        n = Node(self)
        n.cli("display-attach", 145, SPEC)
        n.dev[145].degraded = True
        rc, out = n.cli("display-move", 145, 103)
        self.assertEqual(rc, 0, out); self.assertIn("detached-degraded", out)
        self.assertEqual(n.dev[103].attached, SPEC)

    def test_config_save_refused_keeps_an_owner(self):
        n = Node(self)
        n.cli("display-attach", 145, SPEC, "--follow")
        real = n.Q.save_conf
        def refuse_103(conf):
            if conf["vmid"] == 103:
                raise PermissionError(13, "Permission denied")
            real(conf)
        n.Q.save_conf = refuse_103
        rc, _, err = n.cli_err("display-move", 145, 103)
        self.assertEqual(rc, 1); self.assertIn("done live", err); self.assertIn("saved ownership is unconfirmed", err)
        self.assertNotIn("run display-attach", err)
        self.assertEqual(n.dev[103].attached, SPEC)      # the live move stands
        self.assertEqual(n.conf_kms(145)[0], SPEC)       # the saved owner is still A, never nobody
        self.assertEqual(n.conf_policy(145), "strict,follow")

    def test_config_save_refused_after_unsaved_source(self):
        n = Node(self)
        n.cli("display-attach", 145, SPEC, "--no-persist")
        real = n.Q.save_conf
        def refuse_103(conf):
            if conf["vmid"] == 103:
                raise OSError("destination write refused")
            return real(conf)
        n.Q.save_conf = refuse_103
        rc, _, err = n.cli_err("display-move", 145, 103)
        self.assertEqual(rc, 1); self.assertIn("done live", err); self.assertIn("saved ownership is unconfirmed", err)
        self.assertNotIn("still names", err); self.assertNotIn("run display-attach", err)
        self.assertIsNone(n.conf_kms(145)[0]); self.assertIsNone(n.conf_kms(103)[0])
        self.assertIsNone(n.dev[145].attached); self.assertEqual(n.dev[103].attached, SPEC)

    def test_save_conf_private_temporary(self):
        n = Node(self)
        (n.Q.CONF_DIR / "145.tmp").mkdir()               # another writer's fixed temporary path is in the way
        rc, out = n.cli("display-attach", 145, SPEC)
        self.assertEqual(rc, 0, out); self.assertEqual(n.conf_kms(145)[0], SPEC)
        self.assertEqual([p.name for p in n.Q.CONF_DIR.iterdir() if p.name.endswith(".tmp")], ["145.tmp"])


if __name__ == "__main__":
    unittest.main(verbosity=2)
