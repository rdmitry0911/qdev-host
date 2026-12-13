#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Off-node tests of `qdevctl powerdown-policy VMID keys|none` (args round-trip, config, relay unit) and of the
pre-start hook starting the power relay.

  python3 tests/pve/test_powerdown_policy.py

Same DOUBLES as tests/pve/test_reboot_policy.py (its Node: a qm double with one VM config, a systemctl double
recording argv; qdev_pve's node paths in a temporary directory). Not evidence for PVE itself.
"""
import json, os, sys, unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_reboot_policy import Node, ARGS_118, VMID   # noqa: E402

GROUP = f"-qmp unix:{{run}}/power-relay-{VMID}.qmp,server=on,wait=off"
UNIT = f"qdev-host-power-relay@{VMID}.service"
# an arm64 virt VM's args as osx-over-proxmox writes them (firstboot/stages/arm64.sh arm64_args), shortened
ARGS_ARM = ("-machine highmem=on,highmem-ecam=off,highmem-mmio=off,gic-version=3,msi=gicv2m "
            "-drive if=none,id=osxpve-esp,format=raw,file=/var/lib/vz/images/118/vm-118-esp.raw "
            "-device virtio-blk-pci,drive=osxpve-esp,bootindex=0,disable-legacy=on")


class ArgsPure(unittest.TestCase):
    def setUp(self):
        self.n = Node(self)
        self.Q = self.n.Q
        self.g = GROUP.format(run=self.Q.RUN_DIR)

    def test_round_trip(self):
        Q = self.Q
        for base in (ARGS_118, ARGS_ARM):
            keys = Q.apply_powerdown_policy_args(base, VMID, "keys")
            self.assertEqual(keys, base + " " + self.g)
            self.assertEqual(Q.apply_powerdown_policy_args(keys, VMID, "keys"), keys, "set twice = once")
            self.assertEqual(Q.apply_powerdown_policy_args(keys, VMID, "none"), base, "unset restores the args exactly")
            self.assertEqual(Q.args_powerdown_policy(keys, VMID), "keys")
            self.assertEqual(Q.args_powerdown_policy(base, VMID), "none")

    def test_coexists_with_reboot_policy(self):
        Q = self.Q
        cold = Q.apply_reboot_policy_args(ARGS_ARM, VMID, "cold")
        both = Q.apply_powerdown_policy_args(cold, VMID, "keys")
        self.assertEqual(Q.args_reboot_policy(both, VMID), "cold")
        self.assertEqual(Q.args_powerdown_policy(both, VMID), "keys")
        self.assertEqual(Q.apply_powerdown_policy_args(both, VMID, "none"), cold, "the reboot relay's groups stay")
        self.assertEqual(Q.apply_reboot_policy_args(both, VMID, "reset"), ARGS_ARM + " " + self.g)

    def test_other_vm_and_pve_sockets_untouched(self):
        Q = self.Q
        other = (f"-qmp unix:{Q.RUN_DIR}/power-relay-104.qmp,server=on,wait=off "
                 "-chardev socket,id=uniq-vgpu-qmp,path=/run/uniq-vgpu/118-qmp.sock,server=on,wait=off")
        self.assertEqual(Q.apply_powerdown_policy_args(other, VMID, "none"), other)
        self.assertEqual(Q.args_powerdown_policy(other, VMID), "none")

    def test_bad_policy(self):
        with self.assertRaises(self.Q.QdevError):
            self.Q.apply_powerdown_policy_args(ARGS_118, VMID, "acpi")


class QdevctlRoundTrip(unittest.TestCase):
    def test_keys_none_idempotent(self):
        n = Node(self, args=ARGS_ARM)
        g = GROUP.format(run=n.Q.RUN_DIR)
        rc, out, err = n.qdevctl("powerdown-policy", VMID, "keys")
        self.assertEqual(rc, 0, err)
        self.assertEqual(n.cfg()["args"], ARGS_ARM + " " + g)
        self.assertEqual(n.conf()["powerdown_policy"], "keys")
        self.assertNotIn("powerdown_keys", n.conf(), "no --keys: the relay's default")
        self.assertIn(["systemctl", "enable", "--now", UNIT], n.calls())
        self.assertIn("presses control+option+command+power for 200 ms", out)
        self.assertIn("effective at the next VM start", out)
        self.assertEqual(len([c for c in n.calls() if c[:2] == ["qm", "set"]]), 1)

        rc, out, _ = n.qdevctl("powerdown-policy", VMID, "keys")
        self.assertIn("already carry powerdown policy keys", out)
        self.assertEqual(len([c for c in n.calls() if c[:2] == ["qm", "set"]]), 1, "second keys: no config write")

        rc, out, _ = n.qdevctl("powerdown-policy", VMID)
        self.assertEqual(rc, 0)
        self.assertIn(f"VM {VMID}: powerdown policy keys, keys control+option+command+power 200 ms (args: keys, "
                      "VM not running)", out)

        rc, out, _ = n.qdevctl("powerdown-policy", VMID, "none")
        self.assertEqual(rc, 0)
        self.assertEqual(n.cfg()["args"], ARGS_ARM)
        self.assertEqual(n.conf()["powerdown_policy"], "none")
        self.assertIn(["systemctl", "disable", UNIT], n.calls())
        self.assertIn(["systemctl", "stop", UNIT], n.calls())

    def test_keys_and_hold_recorded(self):
        n = Node(self, args=ARGS_ARM)
        rc, out, err = n.qdevctl("powerdown-policy", VMID, "keys", "--keys", "control+option+command+eject",
                                 "--hold-ms", "500")
        self.assertEqual(rc, 0, err)
        self.assertEqual(n.conf()["powerdown_keys"], "control+option+command+eject")
        self.assertEqual(n.conf()["powerdown_hold_ms"], 500)
        self.assertIn("presses control+option+command+eject for 500 ms", out)

    def test_bad_keys_refused_before_any_change(self):
        # R2 (ruling 094011Z item 1): a trailing LF (accepted by the old '$' match), CR, and an empty element at either
        # end or between two '+' are refused like the rest
        for bad in ("control power", "control+power\nKEY_A", "x" * 121, "", "control+option+command+power\n",
                    "control+option+command+power\r", "control+option+command+power+", "+control", "control++power"):
            with self.subTest(bad=bad):
                n = Node(self, args=ARGS_ARM)
                cpath = n.Q.CONF_DIR / f"{VMID}.json"
                conf0 = cpath.read_bytes() if cpath.exists() else None
                with self.assertRaises(n.Q.QdevError):
                    n.Q.set_powerdown_policy(VMID, "keys", bad)
                self.assertEqual(n.cfg()["args"], ARGS_ARM)
                self.assertEqual(cpath.read_bytes() if cpath.exists() else None, conf0)     # nothing recorded
                self.assertFalse([c for c in n.calls() if c[0] == "systemctl"])

    def test_valid_keys_forms_accepted(self):
        for good in ("control+option+command+power", "eject", "hid:0x0c:0x30", "control+KEY_B", "x" * 120):
            with self.subTest(good=good):
                n = Node(self, args=ARGS_ARM)
                n.Q.set_powerdown_policy(VMID, "keys", good)
                self.assertEqual(n.conf()["powerdown_keys"], good)

    def test_bad_hold_refused(self):
        n = Node(self, args=ARGS_ARM)
        with self.assertRaises(n.Q.QdevError):
            n.Q.set_powerdown_policy(VMID, "keys", None, 10001)
        self.assertEqual(n.cfg()["args"], ARGS_ARM)

    def test_keeps_a_vms_own_hookscript(self):
        n = Node(self, args=ARGS_ARM, hookscript="local:snippets/osxpve-104-hook.sh")
        rc, out, err = n.qdevctl("powerdown-policy", VMID, "keys")
        self.assertEqual(rc, 0, err)
        self.assertEqual(n.cfg()["hookscript"], "local:snippets/osxpve-104-hook.sh")
        self.assertIn("hookscript local:snippets/osxpve-104-hook.sh kept", out)
        self.assertEqual(len([c for c in n.calls() if c[:2] == ["qm", "set"]]), 1, "only the args change")


class PreStart(unittest.TestCase):
    def conf(self, n, **extra):
        n.Q.CONF_DIR.mkdir(parents=True, exist_ok=True)
        c = {"vmid": VMID, "port_addr": "0x08", "previous_hookscript": None, "devices": []}
        c.update(extra)
        (n.Q.CONF_DIR / f"{VMID}.json").write_text(json.dumps(c))

    def test_starts_power_relay_for_keys(self):
        n = Node(self, args=ARGS_ARM)
        self.conf(n, powerdown_policy="keys")
        rc, out, err = n.qdevctl("hook", VMID, "pre-start")
        self.assertEqual(rc, 0, err)
        self.assertIn(["systemctl", "start", UNIT], n.calls())
        self.assertNotIn(["systemctl", "start", f"qdev-host-reboot-relay@{VMID}.service"], n.calls())
        self.assertTrue(n.Q.RUN_DIR.is_dir(), "relay socket directory exists before QEMU starts")

    def test_args_alone_start_it_too(self):
        n = Node(self, args=ARGS_ARM)
        self.conf(n)
        g = GROUP.format(run=n.Q.RUN_DIR)
        n.state.write_text(json.dumps({**n.cfg(), "args": ARGS_ARM + " " + g}))
        rc, out, err = n.qdevctl("hook", VMID, "pre-start")
        self.assertEqual(rc, 0, err)
        self.assertIn(["systemctl", "start", UNIT], n.calls())

    def test_none_starts_nothing(self):
        n = Node(self, args=ARGS_ARM)
        self.conf(n)
        rc, out, err = n.qdevctl("hook", VMID, "pre-start")
        self.assertEqual(rc, 0, err)
        self.assertFalse([c for c in n.calls() if c[:2] == ["systemctl", "start"]])


if __name__ == "__main__":
    unittest.main(verbosity=2)
