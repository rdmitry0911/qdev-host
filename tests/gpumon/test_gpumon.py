#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Off-node tests of uniq-vgpu-gpumon (pve/uniq-vgpu-gpumon): parsers, metrics and the port, against captured samples.

  python3 tests/gpumon/test_gpumon.py

The exporter runs as is (loaded from pve/uniq-vgpu-gpumon). Fixtures, all read-only captures of 2026-12-25 (lane GPUMON):
- amdgpu-raphael-118pvg0-*.fdinfo: /proc/PID/fdinfo of qdev-host-device@118-pvg0 (hz-main, AMD Raphael, kernel 7.0.14-25-pve),
  snapshot A and B about 1.07 s apart (capture tool: _gpumon/tools/capture-samples.sh). fd 9 and fd 10 are one client (52766).
- hzmain-amdgpu-raw-*.json, vilnius20-nvidia-raw-*.json: `uniq-vgpu-gpumon dump --raw` on hz-main (amdgpu) and on .20
  (RTX 3080, NVML through ctypes, driver 595.91.07), two samples about 1 s apart, with qdev-host's control "stats" lines.
- a16-*: the A16 host (arm64, Adreno / msm, kernel 7.3.5-1-pve) R2a read-only capture by osx-over-proxmox, 2026-12-25
  12:39:36Z (_gpumon/from-osxpve-a16-capture-20261225T123936Z, SHA256SUMS verified): fdinfo of qdev-host-device@104-gpu0r
  (fd 16/17 -> renderD128, drm-driver msm; fd 8 -> card2, drm-driver msm-kms), the devfreq and thermal lists of
  capture-samples.sh, and `dump --raw` of the b25b444 exporter (two samples about 1 s apart, VM 104 idle).
Doubles: a fake /proc and /sys tree (files and symlinks in a temp dir), a fake QMP server and a fake qdev-host control socket,
each scoped to one test. They are not evidence for a host, a QEMU or a guest.
"""
import importlib.machinery
import importlib.util
import json
import os
import socket
import sys
import tempfile
import threading
import types
import unittest
from unittest.mock import patch

HERE = os.path.dirname(os.path.abspath(__file__))
FIX = os.path.join(HERE, "fixtures")
SRC = os.path.join(HERE, "..", "..", "pve", "uniq-vgpu-gpumon")
sys.dont_write_bytecode = True
loader = importlib.machinery.SourceFileLoader("gpumon", SRC)
spec = importlib.util.spec_from_loader("gpumon", loader)
G = importlib.util.module_from_spec(spec)
loader.exec_module(G)


def fx(name):
    with open(os.path.join(FIX, name)) as f:
        return f.read()


def raw(name):
    with open(os.path.join(FIX, name)) as f:
        return json.load(f)


def client(text, pid, gpu=None):
    c = G.parse_fdinfo(text)
    c["pid"], c["gpu"] = pid, gpu or c["pdev"] or c["driver"]
    return c


def sample(t, clients=(), vms=None, cards=None, nvml=None, qdev=None, cpu=None):
    return {"t": t, "clients": list(clients), "vms": vms or {}, "cards": cards or {}, "nvml": nvml or {},
            "qdev": qdev or {}, "proc_cpu": cpu or {}}


def vm(name, pids, qdev_pids=None):
    return {"name": name, "qemu_pid": pids[0], "qmp": "", "devs": {}, "pids": pids, "qdev_pids": qdev_pids or pids[1:]}


class ParserTest(unittest.TestCase):
    def test_fdinfo_amdgpu_captured(self):
        c = G.parse_fdinfo(fx("amdgpu-raphael-118pvg0-fd10-a.fdinfo"))
        self.assertEqual((c["driver"], c["cid"], c["pdev"]), ("amdgpu", "52766", "0000:0d:00.0"))
        self.assertEqual(c["engines"], {"gfx": 111696053762})
        self.assertEqual(c["mem"]["vram"]["resident"], 163876 * 1024)
        self.assertEqual(c["mem"]["gtt"]["resident"], 318964 * 1024)
        self.assertEqual(c["mem"]["gtt"]["shared"], 1280 * 1024)
        self.assertEqual(c["mem"]["cpu"]["resident"], 0)        # drm-resident-cpu wins over the legacy drm-memory-cpu

    def test_fdinfo_legacy_memory_only(self):
        c = G.parse_fdinfo("drm-driver:\tamdgpu\ndrm-client-id:\t3\ndrm-memory-vram: \t2048 KiB\n")
        self.assertEqual(c["mem"]["vram"]["resident"], 2 << 20)

    def test_fdinfo_not_drm(self):
        self.assertIsNone(G.parse_fdinfo("pos:\t0\nflags:\t02\nmnt_id:\t29\n"))     # nvidia-drm on .20: no drm- keys

    def test_fdinfo_msm_captured(self):
        c = G.parse_fdinfo(fx("a16-msm-104gpu0r-fd17-a.fdinfo"))
        self.assertEqual((c["driver"], c["cid"]), ("msm", "51"))
        self.assertEqual(c["engines"], {"gpu": 609647491519})
        self.assertEqual(c["cycles"], {"gpu": 276887743280})
        self.assertEqual(c["maxfreq"], {"gpu": 1850000000})
        self.assertEqual(c["mem"]["memory"], {"total": 4277700 * 1024, "shared": 426532 * 1024, "resident": 4277700 * 1024})
        self.assertIsNone(c["pdev"])                               # a platform device: the key comes from the render node
        z = G.parse_fdinfo(fx("a16-msm-104gpu0r-fd16-a.fdinfo"))  # a second, unused context: bare 0, no resident line
        self.assertEqual((z["cid"], z["engines"], z["mem"]["memory"]), ("50", {"gpu": 0}, {"total": 0, "shared": 0}))
        k = G.parse_fdinfo(fx("a16-msmkms-104gpu0r-card2-fd8-a.fdinfo"))   # the display-only card: an id, no stats
        self.assertEqual((k["driver"], k["cid"], k["engines"], k["cycles"], k["mem"]), ("msm-kms", "49", {}, {}, {}))

    def test_sizes(self):
        self.assertEqual(G.parse_size("4112 KiB"), 4112 * 1024)
        self.assertEqual(G.parse_size("3 MiB"), 3 << 20)
        self.assertEqual(G.parse_size("1 GiB"), 1 << 30)
        self.assertEqual(G.parse_size("1000"), 1000)              # bare: bytes (drm_print_memory_stats, unaligned)
        self.assertIsNone(G.parse_size("12 parsecs"))
        self.assertIsNone(G.parse_size(""))

    def test_pp_dpm_captured(self):
        self.assertEqual(G.parse_pp_dpm("0: 400Mhz \n1: 600Mhz *\n2: 2200Mhz \n"), (600, 2200))
        self.assertEqual(G.parse_pp_dpm("0: 1000Mhz \n1: 1800Mhz *\n2: 1800Mhz *\n"), (1800, 1800))
        self.assertEqual(G.parse_pp_dpm(None), (None, None))

    def test_qdev_stats_captured(self):
        line = raw("vilnius20-nvidia-raw-20261225T120448Z.json")["a"]["qdev"]["104"]["pvg0"]["_line"]
        st = G.parse_qdev_stats(line)
        self.assertEqual(st["mode"], "1920x1080")
        self.assertEqual(st["frames"], 69537)
        self.assertIsInstance(st["cpu_s"], float)
        self.assertEqual(st["idle_s"], 0.1)
        self.assertEqual(st["irqs"], 710916)
        self.assertNotIn("intx_fail_last_path", st)               # "none": not a number
        self.assertEqual(st["slots"], {})

    def test_qdev_stats_slots_and_quotes(self):
        st = G.parse_qdev_stats("ok seq=5 mode=0x0 frames=9 slot1_frames=4 slot2_frames=7 note='a b' x=1")
        self.assertEqual(st["slots"], {"1": 4, "2": 7})
        self.assertEqual(st["x"], 1)
        self.assertIsNone(G.parse_qdev_stats("err unknown command"))
        self.assertIsNone(G.parse_qdev_stats(""))

    def test_proc_stat(self):
        self.assertEqual(G.parse_proc_stat("42 (we (i) rd) S 1 2 3 4 5 6 7 8 9 10 111 222 0 0 20 0"), 333)
        self.assertIsNone(G.parse_proc_stat("garbage"))

    def test_norm_pci(self):
        self.assertEqual(G.norm_pci("00000000:61:00.0"), "0000:61:00.0")
        self.assertEqual(G.norm_pci("0000:0D:00.0"), "0000:0d:00.0")
        self.assertIsNone(G.norm_pci("3d00000.gpu"))

    def test_pci_name(self):
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, "pci.ids")
            with open(p, "w") as f:
                f.write("# c\n1002  Advanced Micro Devices, Inc. [AMD/ATI]\n\t164e  Raphael\n\t\t1002 164e  sub\n"
                        "1003  Other\n\t0001  X\n10de  NVIDIA Corporation\n\t2216  GA102 [GeForce RTX 3080 Lite Hash Rate]\n")
            self.assertEqual(G.pci_name("0x1002", "0x164e", [p]), "AMD Raphael")
            self.assertEqual(G.pci_name("0x10de", "0x2216", [p]), "NVIDIA GA102 [GeForce RTX 3080 Lite Hash Rate]")
            self.assertEqual(G.pci_name("0x1002", "0x9999", [p]), "Advanced Micro Devices, Inc. [AMD/ATI]")
            self.assertIsNone(G.pci_name(None, None, [p]))


class ComputeTest(unittest.TestCase):
    def test_amdgpu_captured_guest(self):
        """hz-main 118-pvg0: gfx 111696053762 -> 111819221656 ns over the capture's 1.070 s: 11.51 %."""
        vms = {"118": vm("macOS", [1, 1323764])}
        a = sample(0.0, [client(fx("amdgpu-raphael-118pvg0-fd10-a.fdinfo"), 1323764),
                         client(fx("amdgpu-raphael-118pvg0-fd9-a.fdinfo"), 1323764)], vms, cpu={"1323764": 27615 + 6296})
        b = sample(1.070, [client(fx("amdgpu-raphael-118pvg0-fd10-b.fdinfo"), 1323764)], vms, cpu={"1323764": 27647 + 6301})
        m = G.compute(a, b)
        me = m["vms"]["118"]["me"]
        # fd 9 was read after fd 10 in A (larger counter): the dedup keeps the larger, 111701009362
        self.assertAlmostEqual(me["busy"], (111819221656 - 111701009362) / 1.070e9 * 100, places=6)
        self.assertEqual(me["gpu"], "0000:0d:00.0")
        self.assertEqual(me["vram"], 163876 * 1024)
        self.assertEqual(me["gtt"], 318964 * 1024)
        self.assertAlmostEqual(me["cpu_pct"], 37 / G.HZ / 1.070 * 100, places=6)
        self.assertEqual(m["gpus"]["0000:0d:00.0"]["clients"], 1)

    def test_amdgpu_captured_host(self):
        """hz-main dump --raw: VM 118's job time, the other DRM clients (pids 10997, 11003), the driver's busy %."""
        d = raw("hzmain-amdgpu-raw-20261225T120448Z.json")
        a, b = d["a"], d["b"]
        m = G.compute(a, b)
        dt = b["t"] - a["t"]
        g = m["gpus"]["0000:0d:00.0"]
        gfx118 = (180060128786 - 179813545036) / dt / 1e7
        other = ((110931417438 - 110931291582) + (116270114140 - 116270044339)) / dt / 1e7
        self.assertAlmostEqual(g["engines"]["gfx"], gfx118 + other, places=6)
        self.assertEqual(g["busy_sysfs"], 76)
        self.assertEqual(g["busy"], 76)                            # max(driver busy, clients' job time)
        self.assertEqual(g["name"], "AMD Raphael")
        r = G.reply_for(m, "118", "hz-main", 5)
        self.assertTrue(r["ok"])
        self.assertAlmostEqual(r["me"]["busy"], gfx118, places=6)
        self.assertAlmostEqual(r["others"]["busy"], other, places=6)   # measured, not "76 - me"
        self.assertAlmostEqual(r["me"]["share"], gfx118 / (gfx118 + other) * 100, places=6)   # like with like
        self.assertLessEqual(r["me"]["busy"], r["gpu"]["busy"])
        self.assertEqual(r["me"]["displays"][0]["mode"], "1920x1080")
        self.assertAlmostEqual(r["me"]["displays"][0]["fps"], (68608 - 68562) / dt, places=6)
        self.assertEqual(r["vm"], {"id": "118", "name": "macOS"})

    def test_nvidia_captured(self):
        """.20 dump --raw: VM 104's processes have no NVML sample in B; CT100's 2081609 (not a Proxmox VM) had 45 %."""
        d = raw("vilnius20-nvidia-raw-20261225T120448Z.json")
        a, b = d["a"], d["b"]
        m = G.compute(a, b)
        dt = b["t"] - a["t"]
        r = G.reply_for(m, "104", "Vilnius", 0)
        self.assertEqual(r["gpu"]["name"], "NVIDIA GeForce RTX 3080")
        self.assertEqual(r["gpu"]["vendor"], "nvidia")
        self.assertEqual(r["me"]["gpu"], "0000:61:00.0")
        self.assertIsNone(r["me"]["busy"])
        self.assertEqual(r["me"]["engines"], {})
        nv = b["nvml"]["0000:61:00.0"]
        pids = {str(p) for p in b["vms"]["104"]["pids"]}
        self.assertEqual(r["me"]["vram"], sum(v for p, v in nv["proc_mem"].items() if p in pids))
        self.assertEqual(r["others"]["busy"], 45.0)
        self.assertIsNone(r["me"]["share"])
        self.assertEqual(r["gpu"]["busy"], 22)
        self.assertEqual(r["gpu"]["power_cap_w"], 320.0)
        self.assertAlmostEqual(r["me"]["displays"][0]["fps"], (69584 - 69537) / dt, places=6)
        self.assertEqual(r["me"]["displays"][0]["dev"], "pvg0")    # vt0 has mode 0x0: no display
        self.assertEqual(len(r["me"]["displays"]), 1)
        self.assertEqual(r["gpus"], [])

    def test_nvidia_host_keeps_the_device_reading(self):
        d = raw("vilnius20-nvidia-raw-20261225T120448Z.json")
        a, b = d["a"], d["b"]
        b = json.loads(json.dumps(b))
        b["nvml"]["0000:61:00.0"]["proc_util"]["1985688"] = {"sm": 32.0, "mem": 3.0, "enc": 0.0, "dec": 0.0}
        b["nvml"]["0000:61:00.0"]["util"] = 28
        r = G.reply_for(G.compute(a, b), "104", "Vilnius", 0)
        self.assertEqual(r["me"]["busy"], 32.0)
        self.assertEqual(r["gpu"]["busy"], 28)                    # different sampling windows
        self.assertEqual(r["gpu"]["busy_nvml"], 28)
        self.assertAlmostEqual(r["me"]["share"], 32 / (32 + 45) * 100)   # CT100's 45 % in B is measured too

    def test_nvidia_no_process_readings_and_measured_zero(self):
        d = raw("vilnius20-nvidia-raw-20261225T120448Z.json")
        a, b = d["a"], d["b"]
        nv = b["nvml"]["0000:61:00.0"]
        nv["proc_mem"] = {}
        nv["proc_util"] = {}
        r = G.reply_for(G.compute(a, b), "104", "Vilnius", 0)
        self.assertEqual(r["me"]["gpu"], "0000:61:00.0")
        self.assertIsNone(r["me"]["busy"])
        self.assertIsNone(r["me"]["share"])
        self.assertIsNone(r["others"]["busy"])
        nv["proc_util"]["1985688"] = {"sm": 0.0, "mem": 0.0, "enc": 2.0, "dec": 0.0}
        r = G.reply_for(G.compute(a, b), "104", "Vilnius", 0)
        self.assertEqual(r["me"]["busy"], 0.0)
        self.assertEqual(r["me"]["engines"]["enc"], 2.0)

    def test_msm_captured(self):
        """A16 dump --raw: VM 104's gpu0r (pid 877943) owns msm clients 50 and 51 on 3d00000.gpu, idle in this second."""
        d = raw("a16-msm-raw-20261225T123936Z.json")
        a, b = d["a"], d["b"]
        dt = b["t"] - a["t"]
        r = G.reply_for(G.compute(a, b), "104", "a16", 0)
        self.assertEqual(r["vm"], {"id": "104", "name": "lg-Gram-17"})
        self.assertEqual(r["me"]["gpu"], "3d00000.gpu")            # renderD128's device (no drm-pdev on a platform GPU)
        self.assertEqual(r["me"]["busy"], 0.0)                     # client 51's 609647491519 ns did not move: measured
        self.assertEqual(r["me"]["engines"], {"gpu": 0.0})
        self.assertEqual(r["me"]["mem"], 4277700 * 1024)           # client 51 resident; client 50 total 0
        self.assertAlmostEqual(r["me"]["cpu_pct"], 1 / G.HZ / dt * 100, places=6)   # pid 878193: 2263 -> 2264 ticks
        self.assertEqual((r["gpu"]["clock_mhz"], r["gpu"]["clock_max_mhz"]), (310, 1850))
        self.assertEqual(r["gpu"]["clients"], 2)
        self.assertEqual(r["gpu"]["temp_c"], 41.5)
        self.assertEqual(r["others"]["busy"], 0.0)
        self.assertIsNone(r["me"]["share"])                        # no work on either side
        self.assertEqual(r["me"]["displays"], [])                  # the b25b444 collector found no control socket here
        # derived from the captured sample, not captured: client 51's counter advanced by 40 % of the interval
        b = json.loads(json.dumps(b))
        next(c for c in b["clients"] if c["cid"] == "51")["engines"]["gpu"] += round(0.4 * dt * 1e9)
        r = G.reply_for(G.compute(a, b), "104", "a16", 0)
        self.assertAlmostEqual(r["me"]["busy"], 40.0, places=6)
        self.assertAlmostEqual(r["gpu"]["busy"], 40.0, places=6)
        self.assertEqual(r["others"]["busy"], 0.0)
        self.assertAlmostEqual(r["me"]["share"], 100.0)

    def test_capacity_counter_reset_and_new_client(self):
        base = "drm-driver:\tamdgpu\ndrm-client-id:\t{cid}\ndrm-pdev:\t0000:03:00.0\ndrm-engine-capacity-gfx:\t2\n" \
               "drm-engine-gfx:\t{ns} ns\n"
        vms = {"1": vm("a", [9, 10])}
        cards = {"0000:03:00.0": {"driver": "amdgpu", "name": "AMD X"}}
        a = sample(0.0, [client(base.format(cid=1, ns=10**9), 10), client(base.format(cid=2, ns=5 * 10**9), 10)], vms, cards)
        b = sample(1.0, [client(base.format(cid=1, ns=2 * 10**9), 10), client(base.format(cid=2, ns=4 * 10**9), 10),
                         client(base.format(cid=3, ns=9 * 10**9), 10)], vms, cards)
        me = G.compute(a, b)["vms"]["1"]["me"]
        self.assertAlmostEqual(me["busy"], 50.0)   # cid 1: 1 s / capacity 2; cid 2 went backwards; cid 3 is new
        gone = G.compute(a, sample(1.0, [], vms, cards))["vms"]["1"]["me"]     # its clients closed: 0 on the host's GPU
        self.assertEqual((gone["gpu"], gone["busy"]), ("0000:03:00.0", 0.0))
        self.assertIsNone(G.compute(a, sample(1.0, [], vms))["vms"]["1"]["me"]["busy"])   # no GPU known at all: no number

    def test_engine_cap_100(self):
        t = "drm-driver:\tamdgpu\ndrm-client-id:\t{c}\ndrm-pdev:\t0000:03:00.0\ndrm-engine-gfx:\t{ns} ns\n"
        vms = {"1": vm("a", [9, 10])}
        a = sample(0.0, [client(t.format(c=c, ns=0), 10) for c in (1, 2)], vms)
        b = sample(1.0, [client(t.format(c=c, ns=8 * 10**8), 10) for c in (1, 2)], vms)
        self.assertEqual(G.compute(a, b)["vms"]["1"]["me"]["busy"], 100.0)

    def test_no_vm_and_names(self):
        t = "drm-driver:\tamdgpu\ndrm-client-id:\t{c}\ndrm-pdev:\t0000:03:00.0\ndrm-engine-gfx:\t{ns} ns\n"
        vms = {"1": vm("one", [9, 10]), "2": vm("two", [19, 20])}
        a = sample(0.0, [client(t.format(c=1, ns=0), 10), client(t.format(c=2, ns=0), 20)], vms)
        b = sample(1.0, [client(t.format(c=1, ns=2 * 10**8), 10), client(t.format(c=2, ns=3 * 10**8), 20)], vms)
        m = G.compute(a, b, "names")
        self.assertEqual(G.reply_for(m, "7", "h", 0), {"ok": False, "error": "no_vm"})
        o = G.reply_for(m, "1", "h", 0)["others"]
        self.assertAlmostEqual(o["busy"], 30.0)                   # 50 % job time of all clients - 20 % of this guest
        self.assertEqual([(g["id"], g["name"]) for g in o["guests"]], [("2", "two")])
        self.assertNotIn("guests", G.reply_for(G.compute(a, b), "1", "h", 0)["others"])


class TreeTest(unittest.TestCase):
    """The collectors against a fake /proc, /sys, qemu-server and cgroup tree."""

    def setUp(self):
        self.td = tempfile.TemporaryDirectory()
        self.r = self.td.name
        for d in ("proc", "sys", "qs", "cg", "qrun"):
            os.makedirs(os.path.join(self.r, d))
        self.conf = dict(G.DEFAULTS, VM=[], VMDEV=[], PROC=f"{self.r}/proc", SYS=f"{self.r}/sys", QEMU_SERVER=f"{self.r}/qs",
                         CGROUP=f"{self.r}/cg", QDEV_RUN=f"{self.r}/qrun", PCI_IDS=f"{self.r}/none", NVML="/nonexistent.so")

    def tearDown(self):
        self.td.cleanup()

    def put(self, path, text):
        p = os.path.join(self.r, path)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w") as f:
            f.write(text)

    def link(self, path, target):
        p = os.path.join(self.r, path)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        os.symlink(target, p)

    def proc(self, pid, cmdline="", stat=None):
        self.put(f"proc/{pid}/cmdline", cmdline)
        self.put(f"proc/{pid}/stat", stat or f"{pid} (x) S 1 1 1 0 -1 0 0 0 0 0 7 3 0 0 20 0")

    def test_proxmox_vms(self):
        self.proc(500, "/usr/bin/kvm\0-id\0" "104\0-name\0macos,debug-threads=on\0")
        self.proc(600)
        self.proc(601)
        self.put("qs/104.pid", "500\n")
        self.put("qs/105.pid", "999\n")                            # stale: no such process
        u = "cg/system-qdev\\x2dhost\\x2ddevice.slice/qdev-host-device@104-pvg0.service"
        self.put(f"{u}/cgroup.procs", "600\n")
        self.put(f"{u}/sub/cgroup.procs", "601\n")
        self.put("cg/system-qdev\\x2dhost\\x2ddevice.slice/qdev-host-device@118-pvg0.service/cgroup.procs", "700\n")
        self.put("qrun/104-pvg0/ctl.sock", "")
        self.proc(800, "qemu-system-x86_64\0-name\0stand\0")
        self.proc(801)
        self.put("run/stand.pid", "800")
        self.put("run/qdev.pid", "801")
        self.conf["VM"] = [f"900:warm-6600:{self.r}/run/qmp.sock:{self.r}/run/stand.pid"]
        self.conf["VMDEV"] = [f"900:pvg0:{self.r}/run/qdev.pid:{self.r}/run/ctl.sock"]
        v = G.Host(self.conf).vms()
        self.assertEqual(sorted(v), ["104", "900"])
        self.assertEqual(v["104"]["name"], "macos")
        self.assertEqual(v["104"]["pids"], [500, 600, 601])
        self.assertEqual(v["104"]["qdev_pids"], [600, 601])
        self.assertEqual(v["104"]["devs"]["pvg0"]["ctl"], f"{self.r}/qrun/104-pvg0/ctl.sock")
        self.assertEqual(v["104"]["qmp"], f"{self.r}/qs/104.qmp")
        self.assertEqual(v["900"]["pids"], [800, 801])
        self.assertEqual(v["900"]["devs"]["pvg0"]["ctl"], f"{self.r}/run/ctl.sock")

    def test_clients_and_cards(self):
        self.proc(600)
        self.link("proc/600/fd/9", "/dev/dri/renderD128")
        self.link("proc/600/fd/10", "/dev/dri/renderD128")
        self.link("proc/600/fd/3", "/dev/null")
        self.put("proc/600/fdinfo/9", fx("amdgpu-raphael-118pvg0-fd9-a.fdinfo"))
        self.put("proc/600/fdinfo/10", fx("amdgpu-raphael-118pvg0-fd10-a.fdinfo"))
        dev = "sys/devices/pci0000:00/0000:00:08.1/0000:0d:00.0"
        self.link("sys/class/drm/card0/device", f"{self.r}/{dev}")
        self.link(f"{dev}/driver", f"{self.r}/sys/bus/pci/drivers/amdgpu")
        os.makedirs(f"{self.r}/sys/bus/pci/drivers/amdgpu")
        # values captured on hz-main 2026-12-25 (samples/hzmain-amdgpu-raphael-20261225.txt)
        for k, v in {"vendor": "0x1002", "device": "0x164e", "gpu_busy_percent": "30", "mem_info_vram_used": "190943232",
                     "mem_info_vram_total": "536870912", "mem_info_gtt_used": "429740032", "mem_info_gtt_total": "67042275328",
                     "pp_dpm_sclk": "0: 400Mhz \n1: 600Mhz *\n2: 2200Mhz \n", "pp_dpm_mclk": "0: 1000Mhz \n1: 1800Mhz *\n",
                     "hwmon/hwmon7/temp1_input": "56000", "hwmon/hwmon7/temp1_label": "edge",
                     "hwmon/hwmon7/power1_input": "392000", "hwmon/hwmon7/freq1_input": "600000000",
                     "hwmon/hwmon7/freq1_label": "sclk"}.items():
            self.put(f"{dev}/{k}", v + "\n")
        fdev = "sys/devices/faux/qsm-105-seat1"                    # .20: QSM seats are faux DRM devices
        self.link("sys/class/drm/card1/device", f"{self.r}/{fdev}")
        self.link(f"{fdev}/driver", f"{self.r}/sys/bus/faux/drivers/faux_driver")
        os.makedirs(f"{self.r}/sys/bus/faux/drivers/faux_driver")
        self.proc(601)                                             # an nvidia-drm style fd: no usage stats
        self.link("proc/601/fd/5", "/dev/dri/renderD129")
        self.put("proc/601/fdinfo/5", "pos:\t0\nflags:\t02\nmnt_id:\t29\n")
        h = G.Host(self.conf)
        cl = h.clients(1.0)
        self.assertEqual(len(cl), 2)
        self.assertEqual({(c["pid"], c["gpu"], c["cid"]) for c in cl}, {(600, "0000:0d:00.0", "52766")})
        self.assertEqual(sorted(h.drm_fds), [(600, "10"), (600, "9")])   # 601/5 is not read again until the next walk
        self.assertEqual(len(h.clients(12.0)), 2)                  # the 10 s walk finds every DRM fd again
        self.assertEqual(h.clients(30.0, {"0000:61:00.0": {"driver": "nvidia"}}), [])   # NVIDIA only: no walk at all
        self.assertEqual(len(h.clients(30.0, {"0000:0d:00.0": {"driver": "amdgpu"}})), 2)
        cards = h.cards()
        self.assertEqual(sorted(cards), ["0000:0d:00.0"])
        c = cards["0000:0d:00.0"]
        self.assertEqual((c["driver"], c["busy"], c["vram_total"], c["sclk_mhz"], c["sclk_max_mhz"]),
                         ("amdgpu", 30, 536870912, 600, 2200))
        self.assertEqual((c["temps"], c["power_w"], c["mclk_mhz"]), ({"edge": 56.0}, 0.392, 1800))
        self.put(f"{dev}/gpu_busy_percent", "90\n")
        h.tick()
        self.put(f"{dev}/gpu_busy_percent", "0\n")
        h.tick()
        self.put(f"{dev}/gpu_busy_percent", "60\n")
        self.assertEqual(h.cards()["0000:0d:00.0"]["busy"], 50)    # (90 + 0 + 60) / 3: ticks are averaged in

    def a16_samples(self):
        """The A16 layout of the R2a capture: card1 (adreno, 3d00000.gpu) renders through renderD128; card2 (msm_dpu, the
        display controller, fdinfo msm-kms) is display-only. VM 104's gpu0r holds both; its control socket is control.sock.
        -> (vms, sample A, sample B 1 s later, the DRM fds kept after A)."""
        soc = "sys/devices/platform/soc@0"
        gpu, dpu = f"{soc}/3d00000.gpu", f"{soc}/ae00000.display-subsystem/ae01000.display-controller"
        for card, dev, drv, minors in (("card1", gpu, "adreno", ("card1", "renderD128")),
                                       ("card2", dpu, "msm_dpu", ("card2",))):
            self.link(f"sys/class/drm/{card}/device", f"{self.r}/{dev}")
            self.link(f"{dev}/driver", f"{self.r}/sys/bus/platform/drivers/{drv}")
            os.makedirs(f"{self.r}/sys/bus/platform/drivers/{drv}")
            for m in minors:                                       # DRM minors sit under their parent device
                os.makedirs(f"{self.r}/{dev}/drm/{m}")
        self.link("sys/dev/char/226:128/device", f"{self.r}/{gpu}")
        hottest = 0
        for line in fx("a16-devfreq-thermal-20261225T123936Z.txt").splitlines():
            if line.startswith("#"):
                continue
            name, *kv = line.split()
            kv = dict(x.split("=", 1) for x in kv)
            if name.startswith("thermal_zone"):
                self.put(f"sys/class/thermal/{name}/type", kv["type"] + "\n")
                self.put(f"sys/class/thermal/{name}/temp", kv["temp"] + "\n")
                if "gpu" in kv["type"]:
                    hottest = max(hottest, int(kv["temp"]))
            else:                                                  # 3d00000.gpu, the card's own devfreq
                self.link(f"sys/class/devfreq/{name}/device", f"{self.r}/{gpu}")
                for k in ("cur_freq", "max_freq"):
                    self.put(f"sys/class/devfreq/{name}/{k}", kv[k] + "\n")
        self.assertEqual(hottest, 41800)                           # gpu-1-1-thermal; cpu-2-1-1-thermal's 46100 is no GPU
        # a double, not captured: another devfreq with "gpu" in its name that sorts first; the card's own one wins
        self.link("sys/class/devfreq/1-gpu-bwmon/device", f"{self.r}/{soc}/1-gpu-bwmon")
        self.put("sys/class/devfreq/1-gpu-bwmon/cur_freq", "777000000\n")
        self.proc(878020, "/usr/bin/kvm\0-id\0" "104\0-name\0lg-Gram-17,debug-threads=on\0")
        self.put("qs/104.pid", "878020\n")
        self.proc(877943)
        self.proc(897223)
        self.put("cg/system-qdev\\x2dhost\\x2ddevice.slice/qdev-host-device@104-gpu0r.service/cgroup.procs", "877943\n")
        self.put("cg/system-qdev\\x2dhost\\x2ddisp.slice/qdev-host-disp@104-disp1.service/cgroup.procs", "897223\n")
        self.put("qrun/104-gpu0r/control.sock", "")
        rdev = {}
        for fd, node, name in ((16, "renderD128", "a16-msm-104gpu0r-fd16-a.fdinfo"),
                               (17, "renderD128", "a16-msm-104gpu0r-fd17-a.fdinfo"),
                               (8, "card2", "a16-msmkms-104gpu0r-card2-fd8-a.fdinfo")):
            self.link(f"proc/877943/fd/{fd}", f"/dev/dri/{node}")
            self.put(f"proc/877943/fdinfo/{fd}", fx(name))
            rdev[f"{self.r}/proc/877943/fd/{fd}"] = os.makedev(226, 128 if node == "renderD128" else 2)
        real_stat = os.stat

        def fd_stat(p, *a, **kw):           # the fds' character devices; every other path is the real stat
            return types.SimpleNamespace(st_rdev=rdev[p]) if p in rdev else real_stat(p, *a, **kw)

        h = G.Host(self.conf)
        with patch.object(G.os, "stat", fd_stat):
            v = h.vms()
            a = h.sample(v)
            fds = sorted(h.drm_fds)
            # derived from the capture, not captured: client 51's counter advanced by 0.4 s
            self.put("proc/877943/fdinfo/17",
                     fx("a16-msm-104gpu0r-fd17-a.fdinfo").replace("609647491519 ns", f"{609647491519 + 400000000} ns"))
            b = h.sample(v)
        a["t"], b["t"] = 0.0, 1.0
        return v, a, b, fds

    def test_a16_kms_fd_is_no_client(self):
        _, a, _, fds = self.a16_samples()
        self.assertEqual(sorted((c["pid"], c["cid"], c["gpu"]) for c in a["clients"]),
                         [(877943, "50", "3d00000.gpu"), (877943, "51", "3d00000.gpu")])
        self.assertEqual(fds, [(877943, "16"), (877943, "17")])    # the KMS fd: not read again until the next walk

    def test_a16_display_controller_is_no_gpu(self):
        _, a, _, _ = self.a16_samples()
        self.assertEqual(list(a["cards"]), ["3d00000.gpu"])        # card2 has no render node

    def test_a16_own_devfreq_and_hottest_zone(self):
        _, a, _, _ = self.a16_samples()
        c = a["cards"]["3d00000.gpu"]
        self.assertEqual((c["driver"], c["clk_hz"], c["clk_max_hz"], c["temps"]),
                         ("adreno", 310000000, 1850000000, {"gpu": 41.8}))

    def test_a16_control_socket(self):
        v, _, _, _ = self.a16_samples()
        self.assertEqual(v["104"]["name"], "lg-Gram-17")
        self.assertEqual(v["104"]["devs"]["gpu0r"]["ctl"], f"{self.r}/qrun/104-gpu0r/control.sock")
        self.assertIsNone(v["104"]["devs"]["disp1"]["ctl"])

    def test_a16_reply(self):
        _, a, b, _ = self.a16_samples()
        r = G.reply_for(G.compute(a, b), "104", "a16", 0)
        self.assertEqual(r["gpu"]["name"], "Qualcomm Adreno")
        self.assertEqual(r["gpus"], [])                            # no second "GPU" row in the menu
        self.assertEqual(r["me"]["gpu"], "3d00000.gpu")
        self.assertAlmostEqual(r["me"]["busy"], 40.0)
        self.assertEqual(r["gpu"]["temp_c"], 41.8)

    def test_qdev_stats_socket(self):
        line = raw("vilnius20-nvidia-raw-20261225T120448Z.json")["b"]["qdev"]["104"]["pvg0"]["_line"]
        path = os.path.join(self.r, "ctl.sock")
        srv = socket.socket(socket.AF_UNIX)
        srv.bind(path)
        srv.listen(1)
        got = []

        def serve():
            c, _ = srv.accept()
            got.append(c.recv(100))
            c.sendall(line.encode() + b"\n")
            c.close()

        t = threading.Thread(target=serve)
        t.start()
        st = G.Host(self.conf).qdev_stats(path)
        t.join(5)
        srv.close()
        self.assertEqual(got, [b"stats\n"])
        self.assertEqual(st["frames"], 69584)
        self.assertIsNone(G.Host(self.conf).qdev_stats(os.path.join(self.r, "absent.sock")))


class FakeQmp:
    """A QMP peer on a unix socket: answers from a table, records every command."""

    def __init__(self, path, table):
        self.path, self.table, self.cmds = path, table, []
        self.srv = socket.socket(socket.AF_UNIX)
        self.srv.bind(path)
        self.srv.listen(4)
        self.t = threading.Thread(target=self.loop, daemon=True)
        self.t.start()

    def loop(self):
        while True:
            try:
                c, _ = self.srv.accept()
            except OSError:
                return
            f = c.makefile("rwb")
            f.write(b'{"QMP": {"version": {}, "capabilities": []}}\n')
            f.flush()
            for line in f:
                m = json.loads(line)
                self.cmds.append((m["execute"], m.get("arguments", {})))
                ans = self.table.get(m["execute"], {})
                if callable(ans):
                    ans = ans(m.get("arguments", {}))
                f.write(json.dumps(ans if ("error" in ans or "return" in ans) else {"return": ans}).encode() + b"\n")
                f.flush()
            c.close()

    def close(self):
        self.srv.close()


class PortTest(unittest.TestCase):
    def setUp(self):
        self.td = tempfile.TemporaryDirectory()
        self.qmp = os.path.join(self.td.name, "104.qmp")

    def tearDown(self):
        self.td.cleanup()

    def table(self, chardevs, devices):
        return {"qmp_capabilities": {}, "query-chardev": {"return": chardevs},
                "qom-list": {"return": [{"name": n, "type": f"child<{t}>"} for n, t in devices] + [{"name": "type", "type": "string"}]},
                "chardev-add": {}, "device_add": {}, "device_del": {}, "chardev-remove": {}, "qom-get": {"return": 31}}

    def test_adds_port_on_the_serial_controller(self):
        q = FakeQmp(self.qmp, self.table([{"label": "qga0"}], [("qga0", "virtio-serial-pci"), ("vaux-xhci", "qemu-xhci")]))
        self.assertTrue(G.make_port(self.qmp, "/run/uniq-vgpu-gpumon/104.sock"))
        q.close()
        names = [c for c, _ in q.cmds]
        self.assertEqual(names, ["qmp_capabilities", "qom-list", "query-chardev", "qom-get", "chardev-add", "device_add"])
        self.assertEqual(dict(q.cmds)["qom-get"], {"path": "/machine/peripheral/qga0", "property": "max_ports"})
        add = dict(q.cmds)["chardev-add"]
        self.assertEqual(add["id"], "uvgpu-gpumon")
        self.assertEqual(add["backend"], {"type": "socket", "data": {"addr": {"type": "unix", "data": {
            "path": "/run/uniq-vgpu-gpumon/104.sock"}}, "server": True, "wait": False}})
        self.assertEqual(dict(q.cmds)["device_add"], {"driver": "virtserialport", "id": "uvgpu-gpumon-port", "bus": "qga0.0",
                                                      "chardev": "uvgpu-gpumon", "name": "org.uniq-vgpu.gpumon", "nr": 30})

    def test_pinned_id_is_the_controllers_last(self):
        # AppleVirtIOConsole binds the /dev name to the port id at its first PORT_NAME for the whole boot (it ignores
        # PORT_REMOVE): a fixed id keeps a re-add on the slot of the guest's existing node.
        t = self.table([], [("qsm-direct-serial", "virtio-serial-pci")])
        t["qom-get"] = {"return": 8}
        q = FakeQmp(self.qmp, t)
        self.assertTrue(G.make_port(self.qmp, "/x.sock"))
        q.close()
        self.assertEqual(dict(q.cmds)["qom-get"]["path"], "/machine/peripheral/qsm-direct-serial")
        self.assertEqual(dict(q.cmds)["device_add"]["nr"], 7)
        self.assertEqual(dict(q.cmds)["device_add"]["bus"], "qsm-direct-serial.0")

    def test_unreadable_max_ports_refuses_without_changes(self):
        for ans in ({"error": {"class": "GenericError", "desc": "Property 'max_ports' not found"}}, {"return": 1}):
            t = self.table([], [("qga0", "virtio-serial-pci")])
            t["qom-get"] = ans
            q = FakeQmp(self.qmp, t)
            with self.assertRaises(G.QmpError):
                G.make_port(self.qmp, "/x.sock")
            q.close()
            os.unlink(self.qmp)
            self.assertNotIn("chardev-add", [c for c, _ in q.cmds])
            self.assertNotIn("device_add", [c for c, _ in q.cmds])

    def test_present_port_is_left_alone(self):
        q = FakeQmp(self.qmp, self.table([{"label": "uvgpu-gpumon"}], [("qga0", "virtio-serial-pci"),
                                                                        ("uvgpu-gpumon-port", "virtserialport")]))
        self.assertFalse(G.make_port(self.qmp, "/x.sock"))
        q.close()
        self.assertNotIn("chardev-add", [c for c, _ in q.cmds])
        self.assertNotIn("device_add", [c for c, _ in q.cmds])

    def test_half_state_gets_the_missing_port(self):
        q = FakeQmp(self.qmp, self.table([{"label": "uvgpu-gpumon"}], [("qga0", "virtio-serial-pci")]))
        self.assertTrue(G.make_port(self.qmp, "/x.sock"))
        q.close()
        self.assertEqual([c for c, _ in q.cmds][-1], "device_add")
        self.assertNotIn("chardev-add", [c for c, _ in q.cmds])

    def test_no_serial_controller_refuses_without_changes(self):
        q = FakeQmp(self.qmp, self.table([], [("vaux-xhci", "qemu-xhci")]))
        with self.assertRaises(G.QmpError) as e:
            G.make_port(self.qmp, "/x.sock")
        q.close()
        self.assertIn("virtio-serial", str(e.exception))
        self.assertEqual([c for c, _ in q.cmds], ["qmp_capabilities", "qom-list", "query-chardev"])

    def test_device_add_failure_removes_our_chardev(self):
        t = self.table([], [("qga0", "virtio-serial-pci")])
        t["device_add"] = {"error": {"class": "GenericError", "desc": "Bus 'qga0.0' is full"}}
        q = FakeQmp(self.qmp, t)
        with self.assertRaises(G.QmpError):
            G.make_port(self.qmp, "/x.sock")
        q.close()
        self.assertEqual([c for c, _ in q.cmds][-2:], ["device_add", "chardev-remove"])

    def test_drop_port(self):
        state = {"chr": [{"label": "uvgpu-gpumon"}]}
        t = self.table(None, [("qga0", "virtio-serial-pci"), ("uvgpu-gpumon-port", "virtserialport")])
        t["query-chardev"] = lambda a: {"return": state["chr"]}

        def remove(a):
            state["chr"] = []
            return {}
        t["chardev-remove"] = remove
        q = FakeQmp(self.qmp, t)
        G.drop_port(self.qmp)
        q.close()
        self.assertEqual([c for c, _ in q.cmds], ["qmp_capabilities", "qom-list", "device_del", "query-chardev", "chardev-remove"])
        self.assertEqual(dict(q.cmds)["device_del"], {"id": "uvgpu-gpumon-port"})

    def test_drop_port_reports_exhausted_removal_attempts(self):
        t = self.table([{"label": "uvgpu-gpumon"}], [("uvgpu-gpumon-port", "virtserialport")])
        t["chardev-remove"] = {"error": {"class": "GenericError", "desc": "chardev is busy"}}
        q = FakeQmp(self.qmp, t)
        self.addCleanup(q.close)
        with patch.object(G.time, "sleep"):
            with self.assertRaisesRegex(G.QmpError, "chardev is busy"):
                G.drop_port(self.qmp)
        self.assertEqual(sum(cmd == "chardev-remove" for cmd, _ in q.cmds), 20)


class DetachTest(unittest.TestCase):
    """detach keeps the port by default; --unplug removes it (the guest keeps its node until it reboots)."""

    def setUp(self):
        self.td = tempfile.TemporaryDirectory()
        self.qmp = os.path.join(self.td.name, "104.qmp")
        self.state = {"chr": [{"label": "uvgpu-gpumon"}], "dev": [("qsm-direct-serial", "virtio-serial-pci"),
                                                                    ("uvgpu-gpumon-port", "virtserialport")]}
        st = self.state

        def remove(a):
            st["chr"] = []
            return {}

        def delete(a):
            st["dev"] = [d for d in st["dev"] if d[0] != a["id"]]
            return {}
        self.q = FakeQmp(self.qmp, {
            "qmp_capabilities": {}, "query-chardev": lambda a: {"return": st["chr"]},
            "qom-list": lambda a: {"return": [{"name": n, "type": f"child<{t}>"} for n, t in st["dev"]]},
            "device_del": delete, "chardev-remove": remove})
        host = types.SimpleNamespace(vms=lambda: {"104": {"qmp": self.qmp}})
        self.patches = [patch.object(G, "load_conf", lambda: dict(G.DEFAULTS)), patch.object(G, "Host", lambda conf: host)]
        for p in self.patches:
            p.start()

    def tearDown(self):
        for p in self.patches:
            p.stop()
        self.q.close()
        self.td.cleanup()

    def test_detach_keeps_the_port(self):
        with patch("builtins.print") as pr:
            self.assertEqual(G.main(["uniq-vgpu-gpumon", "detach", "104"]), 0)
        names = [c for c, _ in self.q.cmds]
        self.assertNotIn("device_del", names)
        self.assertNotIn("chardev-remove", names)
        self.assertIn("kept (chardev present, port present)", pr.call_args[0][0])

    def test_detach_unplug_removes_port_and_chardev(self):
        with patch("builtins.print") as pr:
            self.assertEqual(G.main(["uniq-vgpu-gpumon", "detach", "104", "--unplug"]), 0)
        names = [c for c, _ in self.q.cmds]
        self.assertLess(names.index("device_del"), names.index("chardev-remove"))
        self.assertEqual(self.state["chr"], [])
        self.assertIn("until it reboots", pr.call_args[0][0])

    def test_detach_unknown_flag_changes_nothing(self):
        with self.assertRaises(SystemExit):
            G.main(["uniq-vgpu-gpumon", "detach", "104", "--force"])
        self.assertEqual(self.q.cmds, [])


class LinkTest(unittest.TestCase):
    def test_answers_stats_and_refuses_other_ops(self):
        class Sampler:
            def reply(self, vid, hostname):
                return {"ok": True, "v": 1, "vm": {"id": vid}, "host": hostname}

        class Svc:
            conf = {"RUN": "/nonexistent"}
            sampler = Sampler()
            hostname = "h"

        link = G.Link(Svc(), "104")
        a, b = socket.socketpair()
        t = threading.Thread(target=link.serve, args=(a,))
        t.start()
        b.sendall(b'{"id":7,"op":"stats"}\nnot json\n[1]\n{"id":8,"op":"connect"}\n')
        f = b.makefile("rb")
        r1, r2 = json.loads(f.readline()), json.loads(f.readline())
        b.close()
        t.join(5)
        a.close()
        self.assertEqual(r1, {"re": 7, "ok": True, "v": 1, "vm": {"id": "104"}, "host": "h"})
        self.assertEqual(r2, {"re": 8, "ok": False, "error": "op"})


class ConfTest(unittest.TestCase):
    def test_conf(self):
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, "gpumon.conf")
            with open(p, "w") as f:
                f.write("# x\nVMS=104 105\nSHOW_OTHERS=names\nVM=900:a:/q:/p\nVM=901:b:/q2:/p2\nVMDEV=900:pvg0:/d\nBOGUS=1\n")
            c = G.load_conf(p)
            self.assertEqual(c["VMS"], "104 105")
            self.assertEqual(c["SHOW_OTHERS"], "names")
            self.assertEqual(c["VM"], ["900:a:/q:/p", "901:b:/q2:/p2"])
            self.assertEqual(c["VMDEV"], ["900:pvg0:/d"])
            self.assertNotIn("BOGUS", c)
            self.assertEqual(G.load_conf(os.path.join(d, "absent"))["VMS"], "")


if __name__ == "__main__":
    unittest.main(verbosity=2)
