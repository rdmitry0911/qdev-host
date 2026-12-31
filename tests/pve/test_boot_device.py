#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Off-node tests of boot devices (qdevctl add --addr): a vfio-user device at its own slot of pcie.0 from the VM's
start, on QEMU's command line, its process started at pre-start and never hot-plugged.

  python3 tests/pve/test_boot_device.py

qdevctl and qdev_pve run as is with the doubles of test_reboot_policy.py (qm, systemctl); a started unit is active and
has its socket.  Not evidence for QEMU itself: the live gate on a VM is.
"""
import json, os, shlex, sys, types, unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from test_reboot_policy import ARGS_118, Node, VMID  # noqa: E402

PLAIN = "-cpu host -device virtio-serial-pci,id=qsm-direct-serial,bus=pcie.0,addr=0x6"


class Boot(unittest.TestCase):
    def node(self, args=PLAIN, hookscript=None):
        n = Node(self, args=args, hookscript=hookscript)
        cfg = json.loads(n.state.read_text()); cfg["memory"] = "8192"; n.state.write_text(json.dumps(cfg))
        Q = n.Q
        Q.PLUGIN_DIR = n.d / "plugins"; Q.PLUGIN_DIR.mkdir()
        n.ctl.TB.TB_DIR = n.d / "tb"
        Q.MEM_DIR = n.d / "mem"
        Q.SHARED_MEM_CFG = rf"-readconfig\s+{Q.MEM_DIR}/[0-9]+\.cfg"; Q.SHARED_MEM_PATTERNS[1] = Q.SHARED_MEM_CFG
        Q.SHM_DIR = n.d / "shm"; Q.SHM_DIR.mkdir(); Q.BOOT_START_S = 1
        for p in ("uniq-vgpu", "apple-videotoolbox", "tb-vga"):
            (Q.PLUGIN_DIR / f"{p}.so").write_text("")
        for p in ("uniq-vgpu", "apple-videotoolbox"):
            (Q.PLUGIN_DIR / f"{p}.json").write_text(json.dumps(
                {"shared_memory": True, "env": {"PVG_MAPPER_BRIDGE_SHM": "/uniqvgpu-{vmid}-mapper"}}))
        self.rom = n.d / "gpu.rom"; self.rom.write_text("rom")
        self.running, self.present, self.monitor, self.listens = False, set(), [], True
        Q.vm_running = lambda vmid: self.running
        Q.device_present = lambda vmid, i: i in self.present
        Q.pci_devices = lambda vmid: [{"bus": 0, "slot": 5, "qdev_id": i} for i in self.present]
        Q.mon_cmd = lambda vmid, cmd, **kw: self.monitor.append(cmd)
        real = Q.run

        def run(cmd, check=True, quiet=False):
            if cmd[:2] == ["systemctl", "start"]:
                active = json.loads(n.active.read_text()); active[cmd[2]] = self.listens; n.active.write_text(json.dumps(active))
                dev = cmd[2].split("@", 1)[1].rsplit(".service", 1)[0]
                sock = Q.RUN_DIR / dev / "vfio.sock"
                if self.listens:
                    sock.parent.mkdir(parents=True, exist_ok=True); sock.write_text("")
            return real(cmd, check, quiet)
        Q.run = run
        self.n, self.Q = n, Q
        return n

    def args(self):
        return json.loads(self.n.state.read_text()).get("args", "")

    def gpu(self, **kw):
        kw = {"addr": "0x5", "rom": str(self.rom), "msg_timeout": 60000, "display": False, **kw}
        return self.Q.add_device(VMID, "pvg0", "uniq-vgpu", "xres=1920,yres=1080", **kw)

    def device(self, dev_id="pvg0"):
        opts = [json.loads(b) for a, b in zip(shlex.split(self.args()), shlex.split(self.args())[1:])
                if a == "-device" and b.startswith("{")]
        return [o for o in opts if o["id"] == dev_id]

    def hook(self, phase):
        return self.n.ctl.cmd_hook(types.SimpleNamespace(vmid=VMID, phase=phase))

    def starts(self):
        return [json.loads(x)[2] for x in self.n.log.read_text().splitlines() if json.loads(x)[:2] == ["systemctl", "start"]]

    def test_add_puts_the_device_in_args_and_in_the_list(self):
        self.node(); self.gpu()
        d, = self.device()
        self.assertEqual((d["bus"], d["addr"], d["x-msg-timeout"], d["romfile"]), ("pcie.0", "0x5", 60000, str(self.rom)))
        self.assertTrue(d["socket"]["path"].endswith(f"{VMID}-pvg0/vfio.sock"))
        self.assertIn("qdev-mem", self.args()); self.assertTrue(self.args().startswith(PLAIN))
        row, = self.Q.describe_vm(VMID)["devices"]
        self.assertEqual((row["id"], row["plugin"], row["addr"], row["state"]), ("pvg0", "uniq-vgpu", "0x5", "stopped"))
        self.assertNotIn("tb", self.Q.load_conf(VMID), "no TB bus for a boot device")
        env = (self.Q.UNIT_DIR / f"{VMID}-pvg0.env").read_text()
        self.assertIn("xres=1920", env); self.assertIn(f'PVG_MAPPER_BRIDGE_SHM="/uniqvgpu-{VMID}-mapper"', env)

    def test_a_vm_set_up_by_hand_is_taken_over(self):
        self.node(ARGS_118); self.gpu()
        self.assertEqual(len(self.device()), 1)
        self.assertEqual(self.device()[0]["romfile"], str(self.rom))
        self.assertNotIn("qdev-mem", self.args(), "the VM's own shared memory stays")
        self.assertIn("id=uniq-vgpu-mem", self.args())

    def test_taken_slots_are_refused_before_any_change(self):
        self.node(); self.gpu(); before = self.args()
        for addr, word in (("0x5", "pvg0"), ("0x6", "qsm-direct-serial"), ("0x9", "TB bus"), ("0x0", "0x1 to 0x1f"),
                           ("0x20", "0x1 to 0x1f"), ("5", "0x1 to 0x1f")):
            with self.assertRaises(self.Q.QdevError, msg=addr) as cm:
                self.Q.add_device(VMID, "vt0", "apple-videotoolbox", "", addr=addr)
            self.assertIn(word, str(cm.exception))
        self.assertEqual(self.args(), before)

    def test_wrong_uses_are_refused(self):
        self.node()
        for kw, word in (({"rom": "/nowhere/x.rom"}, "no option ROM"), ({"rom": "x y"}, "absolute path"),
                         ({"bus": "qdev-tb1"}, "pcie.0"), ({"addr": None}, "--addr")):
            with self.assertRaises(self.Q.QdevError, msg=str(kw)) as cm:
                self.gpu(**kw)
            self.assertIn(word, str(cm.exception))
        self.assertEqual(self.args(), PLAIN)

    def test_start_order_and_no_hotplug(self):
        self.node(); self.gpu()
        self.Q.add_device(VMID, "vt0", "apple-videotoolbox", "", addr="0x7", display=False)
        shm = self.Q.SHM_DIR / f"uniqvgpu-{VMID}-mapper"; shm.write_text("old")
        other = self.Q.SHM_DIR / "uniqvgpu-999-mapper"; other.write_text("another VM's")
        self.assertEqual(self.hook("pre-start"), 0)
        self.assertEqual([u.split("@")[1] for u in self.starts()], [f"{VMID}-pvg0.service", f"{VMID}-vt0.service"])
        self.assertFalse(shm.exists()); self.assertTrue(other.exists())
        self.running, self.present = True, {"pvg0", "vt0"}
        self.assertEqual(self.hook("post-start"), 0)
        self.assertEqual(self.monitor, [], "a boot device is never hot-plugged")
        self.running = False
        self.assertEqual(self.hook("post-stop"), 0)
        self.assertFalse(any(json.loads(self.n.active.read_text()).values()))

    def test_the_vm_does_not_start_without_the_process(self):
        self.node(); self.gpu(); self.listens = False
        self.assertEqual(self.hook("pre-start"), 2)

    def test_set_and_remove(self):
        self.node(); self.gpu(); self.running, self.present = True, {"pvg0"}
        msgs = self.Q.update_device(VMID, "pvg0", args="xres=2560,yres=1440")
        self.assertIn("next VM start", " ".join(msgs)); self.assertEqual(self.monitor, [])
        self.assertIn("xres=2560", (self.Q.UNIT_DIR / f"{VMID}-pvg0.env").read_text())
        self.assertEqual(self.Q.find_device(self.Q.load_conf(VMID), "pvg0")["addr"], "0x5")
        self.assertIn("stays", self.Q.detach(VMID, self.Q.load_conf(VMID)["devices"][0], False))
        self.Q.remove_device(VMID, "pvg0")
        self.assertEqual(self.args(), PLAIN); self.assertEqual(self.monitor, [])

    def test_other_devices_keep_it(self):
        self.node(); self.gpu()
        self.Q.add_device(VMID, "dev1", "tb-vga")
        self.assertEqual(len(self.device()), 1)
        self.Q.update_device(VMID, "dev1", args="vram=16"); self.Q.remove_device(VMID, "dev1")
        self.assertEqual(len(self.device()), 1)

    def test_command_line(self):
        self.node()
        old = sys.argv
        try:
            sys.argv = ["qdevctl", "add", str(VMID), "pvg0", "--plugin", "uniq-vgpu", "--addr", "0x5", "--rom", str(self.rom),
                        "--msg-timeout", "60000", "--no-display", "--extra=--qemu-qmp=/run/x.sock"]
            self.assertIn(self.n.ctl.main(), (0, None))
        finally:
            sys.argv = old
        self.assertEqual(len(self.device()), 1)
        self.assertIn("--qemu-qmp=/run/x.sock", (self.Q.UNIT_DIR / f"{VMID}-pvg0.env").read_text())


if __name__ == "__main__":
    unittest.main()
