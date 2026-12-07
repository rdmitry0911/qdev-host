#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Off-node tests of a VM's extra host displays (DISP-PVE-01, L118 U7): the VM-level "displays" setting of
/etc/qdev-host/vms/VMID.json and what it generates.

  python3 tests/pve/test_displays.py

Contract (apple-virgl analysis/20261207-L118-HOST-EXTRA-DISPLAYS-FOLLOW-GUEST.md, sections 4.2 and 5, U7 row):
  "displays": ["HDMI-A-1", ...] gives the VM's display source device (gpu0r unless "display_source" names another)
  display-ports = 1 + n in its --plugin-args (uniq-vgpu U6a, 1..16) and --display-slot-p2p DIR (qdev-host U6b-1:
  DIR/display<k>.sock per slot k), DIR = the source's run directory; and one unit qdev-host-disp@VMID-disp<k> per
  connector k = 1..n running qdev-disp (U4 + U6b-2): --vmid VMID --connector CONN --card cardN --slot k
  --control <source control socket> --display-socket DIR/display<k>.sock [--kms-copy].  The card is the source's own
  --kms card (a DRM lease is granted only from the lessor's own card), from its qdevctl device or, for a source started
  by another tool (osx-over-proxmox's gpu0r), from its unit env file; the connector must exist on that card.  The
  hookscript starts the display units at post-start (after the VM's devices) and stops them at pre-start (stale) and
  post-stop (before the device units).  display-ports is read by the guest once at boot: a change is effective at the
  next VM start.

qdevctl and qdev_pve run as is.  `qm` and `systemctl` are DOUBLES scoped to this file (executables first in PATH):
the qm double keeps one VM config; the systemctl double records argv, answers `is-active` from a state file and
lists the active units of a pattern.  qdev_pve's node paths (CONF_DIR, UNIT_DIR, RUN_DIR, DRM_SYSFS, the snippets
storage, the hook source) point into a temporary directory.  Not evidence for PVE, systemd or qdev-disp themselves;
the E2E on the laptop is.
"""
import configparser, importlib.machinery, importlib.util, io, json, os, shlex, shutil, sys, tempfile, unittest
from contextlib import redirect_stdout, redirect_stderr
from pathlib import Path

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
PVE = os.path.join(ROOT, "pve")
VMID = 102

QM = r'''#!/usr/bin/env python3
import json, os, sys
st = os.environ["FAKE_PVE_STATE"]
cfg = json.load(open(st))
a = sys.argv[1:]
with open(os.environ["FAKE_PVE_LOG"], "a") as f:
    f.write(json.dumps(["qm"] + a) + "\n")
if a[0] == "config":
    for k in sorted(cfg):
        print(f"{k}: {cfg[k]}")
    for k in filter(None, os.environ.get("FAKE_QM_UNREADABLE", "").split(",")):
        # qemu-server's warning for a setting this node cannot parse (R3: check_editable)
        print(f"vm {a[1]} - unable to parse value of '{k}' - unknown setting '{k}'", file=sys.stderr)
elif a[0] == "set":
    i = 2
    while i < len(a):
        if a[i] == "--delete":
            for k in a[i + 1].split(","):
                cfg.pop(k, None)
        else:
            cfg[a[i][2:]] = a[i + 1]
        i += 2
    json.dump(cfg, open(st, "w"))
else:
    sys.exit(2)
'''

SYSTEMCTL = r'''#!/usr/bin/env python3
import fnmatch, json, os, sys
a = sys.argv[1:]
with open(os.environ["FAKE_PVE_LOG"], "a") as f:
    f.write(json.dumps(["systemctl"] + a) + "\n")
active = json.load(open(os.environ["FAKE_ACTIVE"]))
# R3: FAKE_FAIL {"VERB:ARG": rc} makes that call fail (nothing changed), e.g. "stop:UNIT", "list-units:PATTERN"
fail = json.load(open(os.environ["FAKE_FAIL"])) if os.environ.get("FAKE_FAIL") else {}
key = f"{a[0]}:{next((x for x in a[1:] if not x.startswith('--')), '')}"
if key in fail:
    print(f"Failed to {a[0]}: injected failure", file=sys.stderr)
    sys.exit(fail[key])
if a[0] == "is-active":
    print("active" if active.get(a[1]) else "inactive")
    sys.exit(0 if active.get(a[1]) else 3)
if a[0] == "stop":
    active[a[1]] = False
if a[0] == "start":
    active[a[1]] = True
json.dump(active, open(os.environ["FAKE_ACTIVE"], "w"))
if a[0] == "list-units":
    pat = [x for x in a[1:] if not x.startswith("--")][0]
    for u in sorted(active):
        if active[u] and fnmatch.fnmatch(u, pat):
            print(f"{u} loaded active running x")
'''

# VM 102's gpu0r on the laptop (172.16.66.180, read-only 2026-12-07): started by osx-over-proxmox, not a qdevctl device
GPU0R_ENV = ("QDEV_ARGS=--plugin /usr/lib/qdev-host/plugins/uniq-vgpu.so --socket /run/qdev-host/102-gpu0r/vfio.sock "
             "--control /run/qdev-host/102-gpu0r/control.sock --dump-dir /var/lib/qdev-host --vm-name VM102-gpu0r "
             "--plugin-args device-id=0xeeee,guest-page-shift=14,irq=intx,xres=2880,yres=1800,display-ppi=212 "
             "--display-p2p /run/qdev-host/102-gpu0r/display.sock "
             "--kms {dri}/by-path/platform-ae01000.display-controller-card:eDP-1\n"
             'VK_ICD_FILENAMES="/usr/share/vulkan/icd.d/freedreno_icd.json"\n')


def load(name, path):
    loader = importlib.machinery.SourceFileLoader(name, path)
    spec = importlib.util.spec_from_loader(name, loader)
    mod = importlib.util.module_from_spec(spec)
    loader.exec_module(mod)
    return mod


class Node:
    """A PVE node double: VM 102 with qdev-host's hookscript, card2 with eDP-1 and HDMI-A-1, card0 with Unknown-1."""

    def __init__(self, t, devices=None, external_gpu0r=True, displays=None, extra_conf=None, vm_cfg=None,
                 unreadable=""):
        self.d = Path(tempfile.mkdtemp(prefix="pvedisp-"))
        t.addCleanup(shutil.rmtree, self.d, True)
        b = self.d / "bin"; b.mkdir()
        for n, body in (("qm", QM), ("systemctl", SYSTEMCTL)):
            (b / n).write_text(body); (b / n).chmod(0o755)
        self.state, self.log, self.active = self.d / "vm.json", self.d / "calls.log", self.d / "active.json"
        self.fail = self.d / "fail.json"
        self.state.write_text(json.dumps(vm_cfg if vm_cfg is not None else
                                         {"machine": "virt", "hookscript": "local:snippets/qdev-host-hook.pl"}))
        self.active.write_text("{}")
        self.fail.write_text("{}")
        env = {"PATH": f"{b}:{os.environ['PATH']}", "FAKE_PVE_STATE": str(self.state), "FAKE_PVE_LOG": str(self.log),
               "FAKE_ACTIVE": str(self.active), "FAKE_FAIL": str(self.fail), "FAKE_QM_UNREADABLE": unreadable}
        self.old_env = {k: os.environ.get(k) for k in env}
        os.environ.update(env)
        t.addCleanup(self.restore_env)
        sys.path.insert(0, PVE)
        t.addCleanup(lambda: sys.path.remove(PVE))
        for m in ("qdev_pve", "qdev_tb", "qdevctl"):
            sys.modules.pop(m, None)
        self.Q = load("qdev_pve", os.path.join(PVE, "qdev_pve.py")); sys.modules["qdev_pve"] = self.Q
        Q = self.Q
        Q.CONF_DIR = self.d / "etc-vms"; Q.UNIT_DIR = self.d / "etc-units"; Q.RUN_DIR = self.d / "run"
        Q.STATE_DIR = self.d / "state"; Q.PLUGIN_DIR = self.d / "plugins"
        Q.DRM_SYSFS = self.d / "sys-class-drm"
        for c in ("card2-eDP-1", "card2-HDMI-A-1", "card0-Unknown-1"):
            (Q.DRM_SYSFS / c).mkdir(parents=True)
        self.dri = self.d / "dev-dri"
        (self.dri / "by-path").mkdir(parents=True)
        (self.dri / "by-path" / "platform-ae01000.display-controller-card").symlink_to("../card2")
        Q.PLUGIN_DIR.mkdir()
        (Q.PLUGIN_DIR / "uniq-vgpu.so").write_text("")
        snip = self.d / "snippets"; snip.mkdir()
        Q.HOOK_SRC = self.d / "hook-src.pl"; Q.HOOK_SRC.write_text("#!/usr/bin/perl\n")
        Q.snippets_dir = lambda: (snip, "local")
        Q.vm_node = lambda vmid: None
        Q.vm_running = lambda vmid: False
        Q.read_vm_config = lambda vmid: Q.vm_config(vmid)
        self.ctl = load("qdevctl", os.path.join(PVE, "qdevctl"))
        conf = {"vmid": VMID, "devices": devices or [], "port_addr": "0x08", "previous_hookscript": None}
        if displays is not None:
            conf["displays"] = displays
        conf.update(extra_conf or {})
        Q.CONF_DIR.mkdir(parents=True)
        (Q.CONF_DIR / f"{VMID}.json").write_text(json.dumps(conf))
        if external_gpu0r:
            Q.UNIT_DIR.mkdir(parents=True)
            (Q.UNIT_DIR / f"{VMID}-gpu0r.env").write_text(GPU0R_ENV.format(dri=self.dri))

    def restore_env(self):
        for k, v in self.old_env.items():
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v

    def qdevctl(self, *argv):
        out, err = io.StringIO(), io.StringIO()
        old = sys.argv
        sys.argv = ["qdevctl", *map(str, argv)]
        try:
            with redirect_stdout(out), redirect_stderr(err):
                try:
                    rc = self.ctl.main()
                except SystemExit as e:
                    rc = e.code
        finally:
            sys.argv = old
        return rc, out.getvalue(), err.getvalue()

    def calls(self):
        return [json.loads(l) for l in self.log.read_text().splitlines()] if self.log.exists() else []

    def conf(self):
        return json.loads((self.Q.CONF_DIR / f"{VMID}.json").read_text())

    def env_args(self, name):
        """QDEV_ARGS of a device's (or an externally started source's) env file, UNIT_DIR/NAME.env."""
        return self.args_of(self.Q.UNIT_DIR / f"{name}.env")

    def disp_env(self, k):
        """R3: display sink k's env file, in its own namespace UNIT_DIR/disp/VMID-disp<k>.env."""
        return self.Q.UNIT_DIR / "disp" / f"{VMID}-disp{k}.env"

    def disp_args(self, k):
        return self.args_of(self.disp_env(k))

    @staticmethod
    def args_of(path):
        for line in path.read_text().splitlines():
            if line.startswith("QDEV_ARGS="):
                return shlex.split(line[len("QDEV_ARGS="):])
        raise AssertionError(f"{path} has no QDEV_ARGS")


def gpu0r_dev(kms="/dev/dri/card2:eDP-1", args="device-id=0xeeee,xres=2880"):
    return {"id": "gpu0r", "plugin": "uniq-vgpu", "args": args, "bus": "pcie.0", "display": True, "kms": kms,
            "persistent": False, "extra": []}


def opt(argv, name):
    """The value of option NAME in argv (None when absent); asserts it appears at most once."""
    idx = [i for i, a in enumerate(argv) if a == name]
    assert len(idx) <= 1, f"{name} appears {len(idx)} times in {argv}"
    return argv[idx[0] + 1] if idx else None


class SourceArgs(unittest.TestCase):
    """DISP-PVE-01: the display source's own args (a qdevctl device)."""

    def test_dp01_source_gets_ports_and_slot_export(self):
        n = Node(self, devices=[gpu0r_dev(args="device-id=0xeeee,display-ports=7,xres=2880")], external_gpu0r=False,
                 displays=["HDMI-A-1", "DP-1"])
        Q = n.Q
        argv = Q.build_args(VMID, n.conf()["devices"][0])
        self.assertEqual(opt(argv, "--plugin-args").split(","), ["device-id=0xeeee", "xres=2880", "display-ports=3"],
                         "display-ports = 1 + n replaces a stale value, the other plugin args kept in order")
        self.assertEqual(opt(argv, "--display-slot-p2p"), str(Q.RUN_DIR / f"{VMID}-gpu0r"))
        self.assertEqual(opt(argv, "--display-p2p"), str(Q.RUN_DIR / f"{VMID}-gpu0r" / "display.sock"),
                         "port 0's export unchanged")
        self.assertEqual(opt(argv, "--kms"), "/dev/dri/card2:eDP-1")
        self.assertEqual(Q.display_source_args(VMID, n.conf()),
                         ("display-ports=3", ["--display-slot-p2p", str(Q.RUN_DIR / f"{VMID}-gpu0r")]))

    def test_dp02_no_displays_no_change(self):
        n = Node(self, devices=[gpu0r_dev()], external_gpu0r=False)
        argv = n.Q.build_args(VMID, n.conf()["devices"][0])
        self.assertEqual(opt(argv, "--plugin-args"), "device-id=0xeeee,xres=2880")
        self.assertIsNone(opt(argv, "--display-slot-p2p"))
        self.assertEqual(n.Q.display_source_args(VMID, n.conf()), ("", []))
        self.assertEqual(n.Q.display_ports(n.conf()), 0)

    def test_dp03_only_the_source_device(self):
        kb = {"id": "kb0", "plugin": "uniq-vgpu", "args": "backend=keyboard", "bus": "qdev-tb0", "display": False,
              "kms": None, "persistent": False, "extra": []}
        n = Node(self, devices=[gpu0r_dev(), kb], external_gpu0r=False, displays=["HDMI-A-1"])
        argv = n.Q.build_args(VMID, n.conf()["devices"][1])
        self.assertEqual(opt(argv, "--plugin-args"), "backend=keyboard")
        self.assertIsNone(opt(argv, "--display-slot-p2p"))

    def test_dp04_named_source(self):
        dev = gpu0r_dev(); dev["id"] = "pvg0"
        n = Node(self, devices=[dev], external_gpu0r=False, displays=["HDMI-A-1"], extra_conf={"display_source": "pvg0"})
        argv = n.Q.build_args(VMID, n.conf()["devices"][0])
        self.assertIn("display-ports=2", opt(argv, "--plugin-args").split(","))
        self.assertEqual(opt(argv, "--display-slot-p2p"), str(n.Q.RUN_DIR / f"{VMID}-pvg0"))


class DisplayUnits(unittest.TestCase):
    """DISP-PVE-02: one qdev-disp unit per connector."""

    def test_dp10_unit_name(self):
        n = Node(self)
        self.assertEqual(n.Q.unit_name(VMID, "disp1", "display-sink"), f"qdev-host-disp@{VMID}-disp1.service")
        self.assertEqual(n.Q.unit_name(VMID, "gpu0r"), f"qdev-host-device@{VMID}-gpu0r.service", "unchanged")

    def test_dp11_external_source_card_from_its_env(self):
        n = Node(self, displays=["HDMI-A-1"])
        Q = n.Q
        Q.write_disp_env(VMID, n.conf(), 1)
        run = Q.RUN_DIR / f"{VMID}-gpu0r"
        self.assertEqual(n.disp_args(1),
                         ["--vmid", str(VMID), "--connector", "HDMI-A-1", "--card", "card2", "--slot", "1",
                          "--control", str(run / "control.sock"), "--display-socket", str(run / "display1.sock")])
        self.assertEqual(oct(n.disp_env(1).stat().st_mode & 0o777), oct(0o640))
        self.assertFalse((Q.UNIT_DIR / f"{VMID}-disp1.env").exists(), "R3: not in the devices' namespace")

    def test_dp12_qdevctl_source_card_and_kms_copy(self):
        n = Node(self, devices=[gpu0r_dev()], external_gpu0r=False, displays=["eDP-1", "HDMI-A-1"],
                 extra_conf={"display_kms_copy": True})
        Q = n.Q
        Q.write_disp_env(VMID, n.conf(), 2)
        argv = n.disp_args(2)
        self.assertEqual(opt(argv, "--card"), "card2")
        self.assertEqual(opt(argv, "--connector"), "HDMI-A-1")
        self.assertEqual(opt(argv, "--slot"), "2")
        self.assertEqual(opt(argv, "--display-socket"), str(Q.RUN_DIR / f"{VMID}-gpu0r" / "display2.sock"))
        self.assertIn("--kms-copy", argv)

    def test_dp13_connector_not_on_the_sources_card(self):
        n = Node(self, displays=["Unknown-1"])
        with self.assertRaises(n.Q.QdevError) as e:
            n.Q.write_disp_env(VMID, n.conf(), 1)
        self.assertIn("card2", str(e.exception))
        self.assertFalse(n.disp_env(1).exists())
        self.assertFalse((n.Q.UNIT_DIR / f"{VMID}-disp1.env").exists())

    def test_dp14_source_without_kms(self):
        n = Node(self, devices=[gpu0r_dev(kms=None)], external_gpu0r=False, displays=["HDMI-A-1"])
        with self.assertRaises(n.Q.QdevError) as e:
            n.Q.write_disp_env(VMID, n.conf(), 1)
        self.assertIn("--kms", str(e.exception))

    def test_dp15_source_missing(self):
        n = Node(self, external_gpu0r=False, displays=["HDMI-A-1"])
        with self.assertRaises(n.Q.QdevError):
            n.Q.write_disp_env(VMID, n.conf(), 1)

    def test_dp16_slot_out_of_range(self):
        n = Node(self, displays=["HDMI-A-1"])
        for k in (0, 2):
            with self.assertRaises(n.Q.QdevError):
                n.Q.write_disp_env(VMID, n.conf(), k)


class SetDisplays(unittest.TestCase):
    """DISP-PVE-03: `qdevctl displays VMID [CONNECTOR ...]` and `qdevctl display-args VMID`."""

    def test_dp20_set_print_clear(self):
        n = Node(self)
        rc, out, err = n.qdevctl("displays", VMID, "HDMI-A-1")
        self.assertEqual(rc, 0, err)
        self.assertEqual(n.conf()["displays"], ["HDMI-A-1"])
        self.assertIn("next VM start", out)
        self.assertIn("display-ports=2", out, "an external source: the args its own start must add")
        rc, out, err = n.qdevctl("displays", VMID)
        self.assertEqual(rc, 0, err)
        self.assertIn(f"disp1: HDMI-A-1 qdev-host-disp@{VMID}-disp1.service", out)
        rc, out, err = n.qdevctl("display-args", VMID)
        self.assertEqual(rc, 0, err)
        self.assertEqual(out.splitlines(), ["PLUGIN_ARGS=display-ports=2",
                                            f"QDEV_ARGS=--display-slot-p2p {n.Q.RUN_DIR / f'{VMID}-gpu0r'}"])
        rc, out, err = n.qdevctl("displays", VMID, "--clear")
        self.assertEqual(rc, 0, err)
        self.assertNotIn("displays", n.conf())
        rc, out, err = n.qdevctl("display-args", VMID)
        self.assertEqual((rc, out), (0, ""))

    def test_dp21_kms_copy_flag(self):
        n = Node(self)
        rc, out, err = n.qdevctl("displays", VMID, "HDMI-A-1", "--kms-copy")
        self.assertEqual(rc, 0, err)
        self.assertTrue(n.conf()["display_kms_copy"])
        rc, out, err = n.qdevctl("displays", VMID, "HDMI-A-1", "--no-kms-copy")
        self.assertEqual(rc, 0, err)
        self.assertNotIn("display_kms_copy", n.conf())

    def test_dp22_refused(self):
        for bad in (["HDMI A"], ["HDMI-A-1", "HDMI-A-1"], ["../x"], [f"DP-{i}" for i in range(16)], ["--clear", "DP-1"]):
            n = Node(self)
            before = n.conf()
            rc, out, err = n.qdevctl("displays", VMID, *bad)
            self.assertNotEqual(rc, 0, f"{bad} accepted")
            self.assertEqual(n.conf(), before, f"{bad}: config unchanged")

    def test_dp24_env_format_for_osxpve(self):
        """R2: the env-var contract agreed with osx-over-proxmox (coordinator, 2026-12-07 ~21:00Z): osxpve writes
        /run/qdev-host/VMID-gpu0r-display.env with QDEV_DISPLAY_PLUGIN_SUFFIX=,display-ports=N and
        QDEV_DISPLAY_ARGS=--display-slot-p2p DIR, both "" without displays; `display-args --env` prints exactly that
        file, so its writer needs no mapping.  Empty values leave a systemd ExecStart argv byte-identical (measured,
        u7-systemd-expansion-receipt.txt); here: both assignments are present and empty."""
        n = Node(self)
        rc, out, err = n.qdevctl("display-args", VMID, "--env")
        self.assertEqual((rc, err), (0, ""))
        self.assertEqual(out, 'QDEV_DISPLAY_PLUGIN_SUFFIX=""\nQDEV_DISPLAY_ARGS=""\n')
        rc, out, err = n.qdevctl("displays", VMID, "HDMI-A-1", "DP-2")
        self.assertEqual(rc, 0, err)
        rc, out, err = n.qdevctl("display-args", VMID, "--env")
        self.assertEqual((rc, err), (0, ""))
        run = n.Q.RUN_DIR / f"{VMID}-gpu0r"
        self.assertEqual(out, 'QDEV_DISPLAY_PLUGIN_SUFFIX=",display-ports=3"\n'
                              f'QDEV_DISPLAY_ARGS="--display-slot-p2p {run}"\n')
        rc, out, err = n.qdevctl("display-args", VMID)
        self.assertEqual(out.splitlines(), ["PLUGIN_ARGS=display-ports=3", f"QDEV_ARGS=--display-slot-p2p {run}"],
                         "the plain form is unchanged")

    def test_dp23_fifteen_is_the_limit(self):
        n = Node(self)
        rc, out, err = n.qdevctl("displays", VMID, *[f"DP-{i}" for i in range(15)])
        self.assertEqual(rc, 0, err)
        self.assertEqual(n.Q.display_ports(n.conf()), 16)


class Hook(unittest.TestCase):
    """DISP-PVE-04: the hookscript phases."""

    def test_dp30_post_start_starts_display_units(self):
        n = Node(self, displays=["HDMI-A-1"])
        rc, out, err = n.qdevctl("hook", VMID, "post-start")
        self.assertEqual(rc, 0, err)
        unit = f"qdev-host-disp@{VMID}-disp1.service"
        calls = n.calls()
        self.assertIn(["systemctl", "start", unit], calls)
        self.assertLess(calls.index(["systemctl", "reset-failed", unit]), calls.index(["systemctl", "start", unit]))
        self.assertEqual(opt(n.disp_args(1), "--connector"), "HDMI-A-1")
        self.assertIn("disp1", out)

    def test_dp31_post_start_error_is_reported_not_fatal(self):
        n = Node(self, displays=["Unknown-1", "HDMI-A-1"])
        rc, out, err = n.qdevctl("hook", VMID, "post-start")
        self.assertEqual(rc, 1)
        self.assertIn("disp1", err)
        self.assertNotIn(["systemctl", "start", f"qdev-host-disp@{VMID}-disp1.service"], n.calls())
        self.assertIn(["systemctl", "start", f"qdev-host-disp@{VMID}-disp2.service"], n.calls(),
                      "the other connector still starts")

    def test_dp31b_slot_file_error_is_that_slots(self):
        """R3 (QMAC 20261207T212332Z item 5): an OSError writing slot 1's env file (here: a directory in its place)
        is slot 1's error line and rc 1; slot 2 still gets its env file and starts."""
        n = Node(self, displays=["HDMI-A-1", "DP-2"])
        (n.Q.DRM_SYSFS / "card2-DP-2").mkdir()
        n.disp_env(1).mkdir(parents=True)
        rc, out, err = n.qdevctl("hook", VMID, "post-start")
        self.assertEqual(rc, 1, err)
        self.assertIn("disp1", err)
        self.assertNotIn("Traceback", err)
        self.assertNotIn(["systemctl", "start", f"qdev-host-disp@{VMID}-disp1.service"], n.calls())
        self.assertIn(["systemctl", "start", f"qdev-host-disp@{VMID}-disp2.service"], n.calls(),
                      "slot 2 still starts")
        self.assertEqual(opt(n.disp_args(2), "--connector"), "DP-2")

    def test_dp31c_source_env_parse_error_is_reported(self):
        """R3: a ValueError parsing the external source's env (an unbalanced quote) is reported for each slot, rc 1,
        no traceback."""
        n = Node(self, displays=["HDMI-A-1", "DP-2"])
        (n.Q.UNIT_DIR / f"{VMID}-gpu0r.env").write_text('QDEV_ARGS=--kms "/dev/dri/card2:eDP-1\n')
        rc, out, err = n.qdevctl("hook", VMID, "post-start")
        self.assertEqual(rc, 1, err)
        self.assertIn("disp1", err)
        self.assertIn("disp2", err)
        self.assertNotIn("Traceback", err)
        self.assertFalse([c for c in n.calls() if c[:2] == ["systemctl", "start"]])

    def test_dp32_post_stop_stops_display_units_first(self):
        n = Node(self, displays=["HDMI-A-1"])
        n.active.write_text(json.dumps({f"qdev-host-disp@{VMID}-disp1.service": True,
                                        f"qdev-host-disp@{VMID}-disp3.service": True,
                                        f"qdev-host-device@{VMID}-gpu0r.service": True}))
        rc, out, err = n.qdevctl("hook", VMID, "post-stop")
        self.assertEqual(rc, 0, err)
        calls = n.calls()
        stops = [c[2] for c in calls if c[:2] == ["systemctl", "stop"]]
        for u in (f"qdev-host-disp@{VMID}-disp1.service", f"qdev-host-disp@{VMID}-disp3.service"):
            self.assertIn(u, stops, "a display unit no longer in the config is stopped too")
            self.assertLess(stops.index(u), stops.index(f"qdev-host-device@{VMID}-gpu0r.service"),
                            "display units stop before the source")

    def test_dp33_pre_start_stops_stale_display_units(self):
        n = Node(self, displays=["HDMI-A-1"])
        n.active.write_text(json.dumps({f"qdev-host-disp@{VMID}-disp1.service": True}))
        rc, out, err = n.qdevctl("hook", VMID, "pre-start")
        self.assertEqual(rc, 0, err)
        self.assertIn(["systemctl", "stop", f"qdev-host-disp@{VMID}-disp1.service"], n.calls())
        self.assertFalse([c for c in n.calls() if c[:2] == ["systemctl", "start"]], "nothing starts before QEMU")

    def test_dp35_post_stop_failed_sink_stop_is_reported(self):
        """R3 (QMAC 20261207T212332Z item 4): a display unit whose stop fails is reported (rc 1), not claimed
        stopped; the other display unit is still stopped, and every display stop is attempted before the source."""
        n = Node(self, displays=["HDMI-A-1"])
        d1, d3 = f"qdev-host-disp@{VMID}-disp1.service", f"qdev-host-disp@{VMID}-disp3.service"
        src = f"qdev-host-device@{VMID}-gpu0r.service"
        n.active.write_text(json.dumps({d1: True, d3: True, src: True}))
        n.fail.write_text(json.dumps({f"stop:{d1}": 1}))
        rc, out, err = n.qdevctl("hook", VMID, "post-stop")
        self.assertEqual(rc, 1, "a failed display stop is a failure")
        self.assertIn(f"could not stop display unit {d1}", err)
        stops = [c[2] for c in n.calls() if c[:2] == ["systemctl", "stop"]]
        self.assertIn(d3, stops)
        self.assertLess(max(stops.index(d1), stops.index(d3)), stops.index(src), "display stops before the source")
        self.assertNotIn(["systemctl", "reset-failed", d1], n.calls(), "no cleanup claimed for the unstopped unit")
        self.assertTrue(json.loads(n.active.read_text())[d1], "the double's unit is still active")

    def test_dp36_post_stop_failed_discovery_is_reported(self):
        """R3: a failed `systemctl list-units` of the display units is reported (rc 1); the configured active unit is
        still stopped, before the source."""
        n = Node(self, displays=["HDMI-A-1"])
        d1, src = f"qdev-host-disp@{VMID}-disp1.service", f"qdev-host-device@{VMID}-gpu0r.service"
        n.active.write_text(json.dumps({d1: True, src: True}))
        n.fail.write_text(json.dumps({f"list-units:qdev-host-disp@{VMID}-*": 1}))
        rc, out, err = n.qdevctl("hook", VMID, "post-stop")
        self.assertEqual(rc, 1)
        self.assertIn("could not list", err)
        stops = [c[2] for c in n.calls() if c[:2] == ["systemctl", "stop"]]
        self.assertLess(stops.index(d1), stops.index(src))

    def test_dp37_pre_start_failures_reported_not_claimed(self):
        """R3: at pre-start a failed stale-unit stop and a failed discovery are reported, never as "stopped"; the VM
        still starts (rc 0: pre-start fails only when QEMU could not start, qdev-host-hook.pl)."""
        n = Node(self, displays=["HDMI-A-1", "DP-2"])
        d1, d2 = f"qdev-host-disp@{VMID}-disp1.service", f"qdev-host-disp@{VMID}-disp2.service"
        n.active.write_text(json.dumps({d1: True, d2: True}))
        n.fail.write_text(json.dumps({f"stop:{d1}": 1, f"list-units:qdev-host-disp@{VMID}-*": 1}))
        rc, out, err = n.qdevctl("hook", VMID, "pre-start")
        self.assertEqual(rc, 0, err)
        self.assertIn(f"could not stop display unit {d1}", err)
        self.assertIn("could not list", err)
        self.assertNotIn(f"stopped the still-active display process {d1}", err)
        self.assertIn(f"stopped the still-active display process {d2}", err, "the other stale unit is stopped")

    def test_dp34_no_displays_no_display_calls(self):
        n = Node(self)
        for phase in ("pre-start", "post-start", "post-stop"):
            rc, out, err = n.qdevctl("hook", VMID, phase)
            self.assertEqual(rc, 0, err)
        self.assertFalse([c for c in n.calls() if any("qdev-host-disp@" in x and "*" not in x for x in c)])


class R3Editable(unittest.TestCase):
    """R3 (QMAC 20261207T212332Z item 1): `qdevctl displays` runs check_editable before any change to the VM."""

    def test_dp25_unreadable_setting_nothing_changed(self):
        """A VM that still needs qdev-host's hookscript and has a setting this node's qemu-server cannot read: refused
        with check_editable's reason; no `qm set`, no hook copied, VM config and qdev-host setting unchanged."""
        n = Node(self, vm_cfg={"machine": "virt"}, unreadable="dbus-display")
        vm_before, conf_before = n.state.read_text(), n.conf()
        rc, out, err = n.qdevctl("displays", VMID, "HDMI-A-1")
        self.assertEqual(rc, 1)
        self.assertIn("cannot read (dbus-display)", err)
        self.assertFalse([c for c in n.calls() if c[:2] == ["qm", "set"]], "no qm set")
        self.assertFalse((n.d / "snippets" / "qdev-host-hook.pl").exists(), "no hook copied")
        self.assertEqual(n.state.read_text(), vm_before, "VM config unchanged")
        self.assertEqual(n.conf(), conf_before, "displays setting unchanged")

    def test_dp26_editable_vm_gets_hook_and_setting(self):
        """Positive control: the same VM without the unreadable setting gets the hook and the setting."""
        n = Node(self, vm_cfg={"machine": "virt"})
        rc, out, err = n.qdevctl("displays", VMID, "HDMI-A-1")
        self.assertEqual(rc, 0, err)
        calls = n.calls()
        self.assertIn(["qm", "config", str(VMID)], calls, "check_editable ran")
        qm_set = ["qm", "set", str(VMID), "--hookscript", "local:snippets/qdev-host-hook.pl"]
        self.assertIn(qm_set, calls)
        self.assertLess(calls.index(["qm", "config", str(VMID)]), calls.index(qm_set), "the check comes first")
        self.assertTrue((n.d / "snippets" / "qdev-host-hook.pl").exists())
        self.assertEqual(n.conf()["displays"], ["HDMI-A-1"])


class R3EnvNamespace(unittest.TestCase):
    """R3 (QMAC 20261207T212332Z item 2): a display sink's env file never shares a name with a device's."""

    def kb_disp1(self):
        return {"id": "disp1", "plugin": "uniq-vgpu", "args": "backend=keyboard", "bus": "qdev-tb0", "display": False,
                "kms": None, "persistent": False, "extra": []}

    def check_both(self, n, dev):
        argv = n.env_args(f"{VMID}-disp1")
        self.assertEqual(opt(argv, "--plugin-args"), "backend=keyboard", "the device disp1's args unchanged")
        self.assertEqual(opt(argv, "--vm-name"), f"VM{VMID}-disp1")
        self.assertEqual(opt(n.disp_args(1), "--connector"), "HDMI-A-1", "display 1's args unchanged")

    def test_dp17a_device_disp1_then_display(self):
        dev = self.kb_disp1()
        n = Node(self, devices=[gpu0r_dev(), dev], external_gpu0r=False, displays=["HDMI-A-1"])
        n.Q.write_unit_env(VMID, dev)
        n.Q.write_disp_env(VMID, n.conf(), 1)
        self.check_both(n, dev)

    def test_dp17b_display_then_device_disp1(self):
        dev = self.kb_disp1()
        n = Node(self, devices=[gpu0r_dev(), dev], external_gpu0r=False, displays=["HDMI-A-1"])
        n.Q.write_disp_env(VMID, n.conf(), 1)
        n.Q.write_unit_env(VMID, dev)
        self.check_both(n, dev)

    def ext_disp1(self):
        n = Node(self, external_gpu0r=False, displays=["HDMI-A-1"], extra_conf={"display_source": "disp1"})
        n.Q.UNIT_DIR.mkdir(parents=True, exist_ok=True)
        env = GPU0R_ENV.format(dri=n.dri).replace("gpu0r", "disp1")
        return n, env

    def test_dp17c_external_source_disp1_then_display(self):
        n, env = self.ext_disp1()
        (n.Q.UNIT_DIR / f"{VMID}-disp1.env").write_text(env)
        n.Q.write_disp_env(VMID, n.conf(), 1)
        self.assertEqual((n.Q.UNIT_DIR / f"{VMID}-disp1.env").read_text(), env, "the source's env file unchanged")
        self.assertEqual(opt(n.disp_args(1), "--card"), "card2", "its card read from that file")

    def test_dp17d_display_then_external_source_disp1(self):
        n, env = self.ext_disp1()
        (n.Q.UNIT_DIR / f"{VMID}-disp1.env").write_text(env)
        n.Q.write_disp_env(VMID, n.conf(), 1)
        disp = n.disp_env(1).read_text()
        (n.Q.UNIT_DIR / f"{VMID}-disp1.env").write_text(env)     # the external tool writes its file again
        self.assertEqual(n.disp_env(1).read_text(), disp, "display 1's env file unchanged")
        self.assertEqual(opt(n.disp_args(1), "--slot"), "1")


class R3SourceOptions(unittest.TestCase):
    """R3 (QMAC 20261207T212332Z item 3): the display source's generated options are its effective ones."""

    CONFLICTING = (["--plugin-args=display-ports=1"], ["--plugin-args", "display-ports=1"], ["-adisplay-ports=1"],
                   ["--plugin-a=display-ports=1"], ["--kms=/dev/dri/card0:Unknown-1"], ["--kms", "/dev/dri/card0:X"],
                   ["-K/dev/dri/card0:X"], ["-vK", "/dev/dri/card0:X"], ["--control=/tmp/c.sock"],
                   ["--cont", "/tmp/c.sock"], ["--display-slot-p2p=/tmp/d"], ["--km=/dev/dri/card0:X"])
    FINE = (["--fps=30"], ["--kms-copy"], ["-v"], ["--verbose"], ["--vm-name", "--kms"], ["--qemu-qmp", "/run/x"],
            ["--idle-fps", "5"])

    def test_dp05_conflicting_extra_refused_at_start(self):
        for extra in self.CONFLICTING:
            dev = gpu0r_dev(); dev["extra"] = extra
            n = Node(self, devices=[dev], external_gpu0r=False, displays=["HDMI-A-1"])
            with self.assertRaises(n.Q.QdevError, msg=f"{extra} accepted") as e:
                n.Q.build_args(VMID, n.conf()["devices"][0])
            self.assertIn(extra[0], str(e.exception))
            self.assertIn("display source", str(e.exception))

    def test_dp05b_multiword_extra_refused_before_env_write(self):
        # A single --extra is serialized into QDEV_ARGS before systemd splits it into argv words.
        for extra, owned in (("--plugin-args display-ports=1", "--plugin-args"),
                             ("--kms /dev/dri/card0:X", "--kms"),
                             ("--control /tmp/c.sock", "--control"),
                             ("--display-slot-p2p /tmp/d", "--display-slot-p2p")):
            with self.subTest(extra=extra):
                dev = gpu0r_dev(); dev["extra"] = [extra]
                n = Node(self, devices=[dev], external_gpu0r=False, displays=["HDMI-A-1"])
                with self.assertRaises(n.Q.QdevError) as e:
                    n.Q.write_unit_env(VMID, n.conf()["devices"][0])
                self.assertIn(owned, str(e.exception))
                self.assertFalse((n.Q.UNIT_DIR / f"{VMID}-gpu0r.env").exists())

    def test_dp06b_multiword_extra_refused_before_vm_change(self):
        dev = gpu0r_dev(); dev["extra"] = ["--plugin-args display-ports=1"]
        n = Node(self, devices=[dev], external_gpu0r=False, vm_cfg={"machine": "virt"})
        before = n.conf()
        rc, out, err = n.qdevctl("displays", VMID, "HDMI-A-1")
        self.assertEqual(rc, 1)
        self.assertIn("--plugin-args", err)
        self.assertEqual(n.conf(), before)
        self.assertFalse([c for c in n.calls() if c[:2] == ["qm", "set"]])

    def test_dp06c_bad_extra_quoting_is_reported_before_vm_change(self):
        dev = gpu0r_dev(); dev["extra"] = ["--fps '30"]
        n = Node(self, devices=[dev], external_gpu0r=False, vm_cfg={"machine": "virt"})
        before = n.conf()
        rc, out, err = n.qdevctl("displays", VMID, "HDMI-A-1")
        self.assertEqual(rc, 1)
        self.assertIn("extra", err)
        self.assertNotIn("Traceback", err)
        self.assertEqual(n.conf(), before)
        self.assertFalse([c for c in n.calls() if c[:2] == ["qm", "set"]])

    def test_dp07b_nonconflicting_multiword_extra_is_preserved(self):
        dev = gpu0r_dev(); dev["extra"] = ["--fps 30", "--vm-name --kms"]
        n = Node(self, devices=[dev], external_gpu0r=False, displays=["HDMI-A-1"])
        n.Q.write_unit_env(VMID, n.conf()["devices"][0])
        argv = n.env_args(f"{VMID}-gpu0r")
        self.assertEqual(argv[-4:], ["--fps", "30", "--vm-name", "--kms"])
        self.assertIn("display-ports=2", opt(argv, "--plugin-args").split(","))

    def test_dp06_conflicting_extra_refused_by_displays(self):
        for extra in (["--plugin-args=display-ports=1"], ["--kms", "/dev/dri/card0:X"], ["--control=/tmp/c.sock"]):
            dev = gpu0r_dev(); dev["extra"] = extra
            n = Node(self, devices=[dev], external_gpu0r=False, vm_cfg={"machine": "virt"})
            before = n.conf()
            rc, out, err = n.qdevctl("displays", VMID, "HDMI-A-1")
            self.assertEqual(rc, 1, f"{extra} accepted")
            self.assertIn(extra[0], err)
            self.assertEqual(n.conf(), before, "nothing saved")
            self.assertFalse([c for c in n.calls() if c[:2] == ["qm", "set"]], "no qm set")

    def test_dp07_nonconflicting_extras_kept(self):
        for extra in self.FINE:
            dev = gpu0r_dev(); dev["extra"] = extra
            n = Node(self, devices=[dev], external_gpu0r=False, displays=["HDMI-A-1"])
            argv = n.Q.build_args(VMID, n.conf()["devices"][0])
            self.assertEqual(argv[-len(extra):], extra, f"{extra} appended")
            self.assertIn("display-ports=2", opt(argv, "--plugin-args").split(","))
            i = argv.index("--kms")                     # the generated one (an extra "--kms" may be a value)
            self.assertEqual(argv[i + 1], "/dev/dri/card2:eDP-1")

    def test_dp08_extras_of_another_device_untouched(self):
        kb = {"id": "kb0", "plugin": "uniq-vgpu", "args": "backend=keyboard", "bus": "qdev-tb0", "display": False,
              "kms": None, "persistent": False, "extra": ["--kms=/dev/dri/card0:X"]}
        n = Node(self, devices=[gpu0r_dev(), kb], external_gpu0r=False, displays=["HDMI-A-1"])
        self.assertEqual(n.Q.build_args(VMID, n.conf()["devices"][1])[-1], "--kms=/dev/dri/card0:X")

    def test_dp18_external_source_kms_forms(self):
        """The external source's card is the --kms value qdev-host takes: --kms V, --kms=V, -K V, -KV, last wins."""
        bp = "{dri}/by-path/platform-ae01000.display-controller-card:eDP-1"
        cases = (f"--kms={bp}", f"-K {bp}", f"-K{bp}", f"--kms /dev/dri/card0:Unknown-1 --kms {bp}",
                 f"--kms=/dev/dri/card0:Unknown-1 -K{bp}", f"--vm-name --kms --kms={bp}")
        for kms in cases:
            n = Node(self, displays=["HDMI-A-1"])
            (n.Q.UNIT_DIR / f"{VMID}-gpu0r.env").write_text(
                f"QDEV_ARGS=--plugin /x.so --control /run/qdev-host/102-gpu0r/control.sock {kms.format(dri=n.dri)}\n")
            n.Q.write_disp_env(VMID, n.conf(), 1)
            self.assertEqual(opt(n.disp_args(1), "--card"), "card2", kms)
        n = Node(self, displays=["HDMI-A-1"])
        (n.Q.UNIT_DIR / f"{VMID}-gpu0r.env").write_text(
            f"QDEV_ARGS=--kms {bp.format(dri=n.dri)} --kms=/dev/dri/card0:Unknown-1\n")
        with self.assertRaises(n.Q.QdevError, msg="the last --kms (card0) wins: HDMI-A-1 is not on it"):
            n.Q.write_disp_env(VMID, n.conf(), 1)


class Packaging(unittest.TestCase):
    """DISP-PVE-05: the unit template runs qdev-disp with the env file's args; the packages ship both."""

    def test_dp40_template(self):
        cp = configparser.ConfigParser(interpolation=None, strict=False)
        cp.optionxform = str
        cp.read(os.path.join(PVE, "qdev-host-disp@.service"))
        self.assertEqual(cp["Service"]["EnvironmentFile"], "/etc/qdev-host/units/disp/%i.env",
                         "R3: the display sinks' own env namespace (write_disp_env writes UNIT_DIR/disp/)")
        dev = configparser.ConfigParser(interpolation=None, strict=False)
        dev.optionxform = str
        dev.read(os.path.join(PVE, "qdev-host-device@.service"))
        self.assertEqual(dev["Service"]["EnvironmentFile"], "/etc/qdev-host/units/%i.env", "the devices' unchanged")
        self.assertEqual(cp["Service"]["ExecStart"], "/usr/bin/qdev-disp $QDEV_ARGS")

    def test_dp41_packaged(self):
        rules = Path(ROOT, "debian", "rules").read_text()
        self.assertIn("install -D -m 644 pve/qdev-host-disp@.service "
                      "debian/qdev-host-pve/usr/lib/systemd/system/qdev-host-disp@.service", rules)
        self.assertIn("install -D -m 755 qdev-disp debian/qdev-host/usr/bin/qdev-disp", rules)
        build = [l for l in rules.splitlines() if "$(MAKE)" in l and " qdev-host " in l]
        self.assertTrue(build and " qdev-disp" in build[0], "the package build makes qdev-disp")


if __name__ == "__main__":
    unittest.main(verbosity=2)
