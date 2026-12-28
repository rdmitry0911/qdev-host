#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Off-node tests of the settings the Hardware panel hands to the node service (qdev_host_api.Service).

  python3 tests/pve/test_panel_options.py

The node is test_displays.py's double (qm, systemctl, paths in a temporary directory); pveproxy's answer is a fake
authority that confirms the user it is given.  Not evidence for PVE or the browser: tools/pve-ui-test.mjs is.
"""
import json, os, sys, unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_displays import Node, PVE, VMID, load  # noqa: E402

ROOT, OTHER = "root@pam", "ops@pve"
RAW = ["--display-bus", "unix:path=/run/x.bus", "--plugin", "/opt/x/uniq-vgpu.so"]


class Panel(Node):
    def __init__(self, t, **kw):
        kw.setdefault("vm_cfg", {"machine": "q35", "hookscript": "local:snippets/qdev-host-hook.pl"})
        super().__init__(t, **kw)
        for m in ("qdev_tb", "qdev_host_api"):
            sys.modules.pop(m, None)
        self.TB = load("qdev_tb", os.path.join(PVE, "qdev_tb.py")); sys.modules["qdev_tb"] = self.TB
        self.ctl.TB = self.TB
        self.TB.cfg_path = lambda vmid: self.d / f"tb-{vmid}.cfg"
        self.TB.aml_path = lambda vmid: self.d / f"tb-{vmid}.aml"
        self.TB.peripherals = lambda vmid: set()
        self.api = load("qdev_host_api", os.path.join(PVE, "qdev_host_api.py"))
        self.Q.vm_node = lambda vmid: self.Q.local_node()
        self.Q.live_reboot_policy = self.Q.live_powerdown_policy = lambda vmid: None

        class Authority:
            def authorize(self, user, ticket, vmid, privilege):
                return user
        self.service = self.api.Service({"users": ["*"], "privilege": "VM.Config.HWType"}, Authority())

    def call(self, method, rest="", body=None, user=ROOT, query=None):
        return self.service.handle(method, f"/api/v1/vms/{VMID}{rest}", query or {}, body or {}, user, "t")

    def conf(self):
        return json.loads((self.Q.CONF_DIR / f"{VMID}.json").read_text())

    def vm(self):
        return json.loads(self.state.read_text())


def device(**kw):
    return {"id": "pvg0", "plugin": "uniq-vgpu", "args": "xres=1920", "bus": "qdev-tb0", "display": True, "kms": None,
            "persistent": False, "extra": [], **kw}


class Extra(unittest.TestCase):
    def test_split_and_join(self):
        Q = Panel(self).Q
        rest, opts = Q.split_extra(RAW + ["--fps", "60", "--idle-fps=5", "-v", "-S", "9", "--kms-c"])
        self.assertEqual(rest, RAW)
        self.assertEqual(opts, {"fps": "60", "idle-fps": "5", "verbose": "1", "stats-interval": "9", "kms-copy": "1"})
        self.assertEqual(Q.join_extra(RAW, None, {"fps": 30, "head-origin": "-10,0", "kms-copy": False}),
                         RAW + ["--fps=30", "--head-origin=-10,0"])
        self.assertEqual(Q.join_extra(RAW + ["--fps", "60"], None, {}), RAW)

    def test_unchanged_is_verbatim(self):
        Q = Panel(self).Q
        for old in (RAW + ["--fps", "60"], ["--on-connect", '"/bin/sh -c x"', "--fps", "60"], ["-vf60"]):
            rest, opts = Q.split_extra(old)
            self.assertEqual(Q.join_extra(old, " ".join(rest), opts), old)

    def test_refusals(self):
        Q = Panel(self).Q
        for text, options in (("--nope 1", None), ("--on-connect 'a b'", None), ("--vm-name $X", None), (None, {"fps": 0}),
                              (None, {"fps": "6 --plugin=/x"}), (None, {"panel-id": "a b"}), (None, {"plugin": "/x"})):
            with self.assertRaises(Q.QdevError, msg=(text, options)):
                Q.join_extra([], text, options)

    def test_only_root_changes_free_form(self):
        n = Panel(self, devices=[device(extra=RAW)])
        path = "/devices/pvg0"
        with self.assertRaises(n.api.ApiError) as e:
            n.call("PUT", path, {"extra": "--on-connect /tmp/x"}, OTHER)
        self.assertEqual(e.exception.status, 403)
        with self.assertRaises(n.api.ApiError):
            n.call("PUT", path, {"extra": ""}, OTHER)
        with self.assertRaises(n.api.ApiError):
            n.call("POST", "/devices", {"id": "a", "plugin": "uniq-vgpu", "extra": "--on-connect /tmp/x"}, OTHER)
        self.assertEqual(n.conf()["devices"][0]["extra"], RAW)
        n.call("PUT", path, {"options": {"fps": "60"}, "extra": " ".join(RAW)}, OTHER)
        self.assertEqual(n.conf()["devices"][0]["extra"], RAW + ["--fps=60"])
        n.call("PUT", path, {"extra": "--vm-qmp /run/q.sock"})
        self.assertEqual(n.conf()["devices"][0]["extra"], ["--vm-qmp", "/run/q.sock", "--fps=60"])
        self.assertFalse(n.call("GET", user=OTHER)["may_extra"])

    def test_update_without_extra_keeps_it(self):
        n = Panel(self, devices=[device(extra=RAW)])
        n.call("PUT", "/devices/pvg0", {"args": "xres=1280"})
        self.assertEqual((n.conf()["devices"][0]["extra"], n.conf()["devices"][0]["args"]), (RAW, "xres=1280"))

    def test_add_reaches_the_process(self):
        n = Panel(self)
        n.call("POST", "/devices", {"id": "pvg0", "plugin": "uniq-vgpu", "args": "irq=intx", "bus": "pcie.0",
                                    "options": {"fps": "50"}})
        env = (n.Q.UNIT_DIR / f"{VMID}-pvg0.env").read_text()
        self.assertIn(" --fps=50", env); self.assertIn("irq=intx", env)

    def test_cli(self):
        n = Panel(self, devices=[device(extra=RAW)])
        n.qdevctl("set", VMID, "pvg0", "--extra=--fps=60")
        self.assertEqual(n.conf()["devices"][0]["extra"], ["--fps=60"])
        n.qdevctl("set", VMID, "pvg0")
        self.assertEqual(n.conf()["devices"][0]["extra"], ["--fps=60"])
        n.qdevctl("set", VMID, "pvg0", "--no-extra")
        self.assertEqual(n.conf()["devices"][0]["extra"], [])


class Args(unittest.TestCase):
    def test_list_value(self):
        n = Panel(self)
        ok = n.Q.args_well_formed
        self.assertTrue(ok("v-aux", "backend=keyboard,dev=/dev/input/event1,/dev/input/event2,grab=1"))
        for bad in ("dev", "backend=keyboard,x", "=1", "a=1,,b=2"):
            self.assertFalse(ok("v-aux", bad), bad)
        self.assertFalse(ok("uniq-vgpu", "xres=1,2"))

    def test_known_args_complete_a_sidecar(self):
        n = Panel(self)
        by = lambda: {a["name"]: a for a in next(p for p in n.Q.list_plugins() if p["name"] == "uniq-vgpu")["args"]}
        self.assertFalse(by()["display-ppi"]["more"])
        (n.Q.PLUGIN_DIR / "uniq-vgpu.json").write_text(json.dumps({"args": [{"name": "vram", "type": "int", "default": 9}]}))
        self.assertEqual(by()["vram"]["default"], 9)
        self.assertNotIn("vram_size_mb", by())
        self.assertTrue(by()["display-ppi"]["more"])

    def test_parser_and_table_agree(self):
        """Every argument uniq-vgpu.c parses is offered."""
        import re
        src = open(os.path.join(PVE, "..", "plugins", "uniq-vgpu", "uniq-vgpu.c")).read()
        body = src[src.index("static int pvg_parse_args("):]
        parsed = set(re.findall(r'strcmp\(tok, "([^"]+)"\)', body[:body.index("\n}\n")]))
        table = Panel(self).Q.PLUGIN_ARGS["uniq-vgpu"]
        self.assertEqual(parsed, {x for a in table for x in (a["name"], *a.get("alias", []))})

    def test_host_options_exist(self):
        Q = Panel(self).Q
        for o in Q.HOST_OPTIONS:
            self.assertEqual(Q.QDEV_HOST_LONG[o["name"]], 0 if o["type"] == "bool" else 1)


class VmSettings(unittest.TestCase):
    def test_bus(self):
        n = Panel(self)
        n.call("PUT", "/tb", {"ports": 6, "acpi": "hotplug", "hotplug": "native", "power_controller": "off",
                              "io_reserve": "", "mem_reserve": "64M", "pref64_reserve": "default"})
        self.assertEqual(n.conf()["tb"], {"ports": 6, "acpi": "hotplug", "hotplug": "native", "power-controller": "off",
                                          "io-reserve": "", "mem-reserve": "64M"})
        s = n.call("GET")["tb"]
        self.assertEqual((s["settings"]["io_reserve"], s["settings"]["mem_reserve"], s["settings"]["pref64_reserve"]),
                         ("", "64M", "default"))
        self.assertEqual(len(s["free"]), 6)
        n.call("PUT", "/tb", {"acpi": "auto", "power_controller": "default", "mem_reserve": "default"})
        self.assertEqual(n.conf()["tb"], {"ports": 6, "hotplug": "native", "io-reserve": ""})
        with self.assertRaises(n.Q.QdevError):
            n.call("PUT", "/tb", {"mem_reserve": "32M,x=1"})
        n.call("DELETE", "/tb")
        self.assertNotIn("args", n.vm())
        self.assertFalse((n.Q.CONF_DIR / f"{VMID}.json").exists())

    def test_bus_in_use_stays(self):
        n = Panel(self, devices=[device()], extra_conf={"tb": {"ports": 4}})
        with self.assertRaises(n.Q.QdevError):
            n.call("DELETE", "/tb")

    def test_bus_removal_keeps_a_foreign_hookscript(self):
        n = Panel(self, vm_cfg={"machine": "q35", "hookscript": "local:snippets/mine.sh"}, extra_conf={"tb": {"ports": 4}})
        n.call("DELETE", "/tb")
        self.assertEqual(n.vm()["hookscript"], "local:snippets/mine.sh")

    def test_policies(self):
        n = Panel(self)
        n.call("PUT", "/policies", {"reboot": "cold", "powerdown": "keys", "keys": "control+power", "hold_ms": 300})
        p = n.call("GET")["policies"]
        self.assertEqual((p["reboot"]["policy"], p["reboot"]["args"]), ("cold", "cold"))
        self.assertEqual((p["powerdown"]["args"], p["powerdown"]["keys"], p["powerdown"]["hold_ms"]), ("keys", "control+power", 300))
        n.call("PUT", "/policies", {"powerdown": "keys", "keys": ""})
        self.assertEqual(n.conf()["powerdown_keys"], n.Q.POWERDOWN_KEYS_DEFAULT)
        before = n.vm()
        with self.assertRaises(n.api.ApiError):
            n.call("PUT", "/policies", {"powerdown": "none", "reboot": "nope"})
        self.assertEqual(n.vm(), before)

    def test_policies_outlive_the_last_device(self):
        n = Panel(self, devices=[device(bus="pcie.0")])
        n.call("PUT", "/policies", {"reboot": "cold"})
        n.call("DELETE", "/devices/pvg0", query={"purge_port": ["1"]})
        self.assertEqual(n.conf()["reboot_policy"], "cold")
        self.assertIn("hookscript", n.vm())

    def test_displays(self):
        n = Panel(self)
        d = n.call("GET")["displays"]
        self.assertEqual(([c["name"] for c in d["available"]], d["source"], d["error"]), (["HDMI-A-1"], "gpu0r", None))
        n.call("PUT", "/displays", {"connectors": ["HDMI-A-1"], "kms_copy": True, "source": "gpu0r"})
        self.assertEqual((n.conf()["displays"], n.conf()["display_kms_copy"]), (["HDMI-A-1"], True))
        self.assertNotIn("display_source", n.conf())
        n.call("PUT", "/displays", {"connectors": [], "kms_copy": False, "source": "pvg0"})
        self.assertNotIn("displays", n.conf()); self.assertEqual(n.conf()["display_source"], "pvg0")
        self.assertIn("pvg0", n.call("GET")["displays"]["error"])

    def test_disks_are_roots(self):
        n = Panel(self)
        calls = []
        n.TB.blk_attach_path = lambda *a: calls.append(a) or "ok"
        n.TB.blk_detach = lambda *a: calls.append(a) or "ok"
        n.TB.blk_list = lambda vmid: [{"id": "disk0", "port": "qdev-tb1", "ro": False}]
        n.TB.host_disks = lambda: []
        for args in (("GET", "/disks"), ("POST", "/disks", {"id": "d", "device": "/dev/sdx"}), ("DELETE", "/disks/disk0")):
            with self.assertRaises(n.api.ApiError) as e:
                n.call(*args, user=OTHER)
            self.assertEqual(e.exception.status, 403)
        n.call("POST", "/disks", {"id": "disk1", "device": "/dev/sdx", "bus": "", "serial": "", "ro": True})
        n.call("DELETE", "/disks/disk0")
        self.assertEqual(calls, [(VMID, "disk1", "/dev/sdx", None, True, ""), (VMID, "disk0")])
        for args in (("POST", "/disks", {"id": "d", "device": "/etc/passwd"}), ("DELETE", "/disks/virtio0")):
            with self.assertRaises(n.api.ApiError):
                n.call(*args)


if __name__ == "__main__":
    unittest.main()
