#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Off-node tests of the TB bus's runtime block devices (qdev_tb.blk_attach / blk_detach / blk_list).

  python3 tests/pve/test_tb_blk.py

qdev_tb runs as is against a QMP DOUBLE: a unix socket server in a thread that speaks the QMP greeting, records every
command (and every file descriptor sent with SCM_RIGHTS), and keeps the fd sets and block nodes the commands create.
qemu-server's side (mon_cmd through perl, the VM config, query-pci) is replaced by functions on qdev_pve. The macOS
slot power handshake (power_slot) is a no-op here; it ran live on .20's VM 150 (2026-12-25: attach 15 s, disk in
macOS 2.6 s later, detach 6.4 s, also under a running read). Not evidence for QEMU itself.
"""
import json, os, socket, sys, tempfile, threading, unittest
from pathlib import Path

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.abspath(os.path.join(HERE, "..", "..", "pve")))
import qdev_pve as Q
import qdev_tb as TB

VMID = 150


class FakeQMP:
    """QMP over a unix socket: add-fd, remove-fd, query-fdsets, blockdev-add/-del, query-named-block-nodes,
    device_add (into self.devices). A device in self.devices keeps its node in use (blockdev-del refuses)."""
    def __init__(self, path):
        self.path, self.log, self.fds, self.fdsets, self.nodes, self.devices = path, [], [], {}, {}, {}
        self.next_set = 0
        self.srv = socket.socket(socket.AF_UNIX); self.srv.bind(path); self.srv.listen(4)
        threading.Thread(target=self._serve, daemon=True).start()

    def _serve(self):
        while True:
            try:
                c, _ = self.srv.accept()
            except OSError:
                return
            threading.Thread(target=self._conn, args=(c,), daemon=True).start()

    def _conn(self, c):
        with c:
            self._talk(c)

    def _talk(self, c):
        c.sendall(b'{"QMP": {"version": {}, "capabilities": []}}\n')
        buf = b""
        while True:
            msg, fds, _, _ = socket.recv_fds(c, 65536, 4)
            if not msg:
                return
            buf += msg
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                req = json.loads(line)
                cmd, args = req["execute"], req.get("arguments", {})
                self.log.append((cmd, args, len(fds)))
                try:
                    r = {"return": self._do(cmd, args, fds)}
                except ValueError as e:
                    r = {"error": {"class": "GenericError", "desc": str(e)}}
                fds = []
                c.sendall(json.dumps(r).encode() + b"\n")

    def _do(self, cmd, a, fds):
        if cmd == "qmp_capabilities":
            return {}
        if cmd == "add-fd":
            if not fds:
                raise ValueError("No file descriptor supplied via SCM_RIGHTS")
            self.fds += fds
            i = self.next_set; self.next_set += 1
            self.fdsets[i] = a.get("opaque", "")
            return {"fdset-id": i, "fd": 100 + i}
        if cmd == "remove-fd":
            self.fdsets.pop(a["fdset-id"], None); return {}
        if cmd == "query-fdsets":
            return [{"fdset-id": i, "fds": [{"fd": 100 + i, "opaque": o}]} for i, o in self.fdsets.items()]
        if cmd == "blockdev-add":
            self.nodes[a["node-name"]] = a; return {}
        if cmd == "query-named-block-nodes":
            return [{"node-name": n, "ro": v.get("read-only", False)} for n, v in self.nodes.items()]
        if cmd == "blockdev-del":
            if any(d.get("drive") == a["node-name"] for d in self.devices.values()):
                raise ValueError("Node is in use")
            self.nodes.pop(a["node-name"], None); return {}
        if cmd == "device_add":
            if a.get("fail"):
                raise ValueError("forced failure")
            self.devices[a["id"]] = a; return {}
        raise ValueError(f"unknown command {cmd}")


class TbBlkTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        t = Path(self.tmp.name)
        self.qmp = FakeQMP(str(t / "vm.qmp"))
        self.saved = {k: getattr(Q, k) for k in ("vm_running", "load_conf", "vm_config", "read_vm_config", "mon_cmd",
                                                  "pci_devices", "RUN_DIR", "log")}
        self.saved_tb = {k: getattr(TB, k) for k in ("QMP_SOCK", "power_slot")}
        TB.QMP_SOCK = str(t / "vm.qmp")
        TB.power_slot = lambda *a, **k: None
        self.conf = {"vmid": VMID, "devices": [], "tb": {"ports": 4}}
        self.vmcfg = {"machine": "q35", "tags": "macos", "args": "-readconfig /var/lib/qdev-host/tb/150.cfg"}
        self.ports = ["qdev-tb0", "qdev-tb1", "qdev-tb2", "qdev-tb3"]
        self.mon = []
        Q.vm_running = lambda vmid: True
        Q.load_conf = lambda vmid: self.conf
        Q.vm_config = Q.read_vm_config = lambda vmid: self.vmcfg
        Q.RUN_DIR = t / "run"
        Q.log = lambda msg: None
        Q.pci_devices = lambda vmid: [{"qdev_id": i, "parent": d["bus"]} for i, d in self.qmp.devices.items()]

        def mon_cmd(vmid, cmd, **p):
            self.mon.append((cmd, p))
            if cmd == "qom-list":
                return [{"name": n} for n in self.ports + list(self.qmp.devices)]
            if cmd == "device_del":
                self.qmp.devices.pop(p["id"], None); return {}
            raise Q.QdevError(f"unexpected {cmd}")
        Q.mon_cmd = mon_cmd
        self.dev = open(os.devnull, "rb")

    def tearDown(self):
        for k, v in self.saved.items():
            setattr(Q, k, v)
        for k, v in self.saved_tb.items():
            setattr(TB, k, v)
        self.qmp.srv.close(); self.dev.close()
        for fd in self.qmp.fds:
            os.close(fd)
        self.tmp.cleanup()

    def blockdev(self):
        """A block device fd: fstat of /dev/null is a character device, so fake S_ISBLK for the check."""
        return self.dev.fileno()

    def attach(self, qid="disk1", **kw):
        real = TB.stat.S_ISBLK
        TB.stat.S_ISBLK = lambda mode: True
        try:
            return TB.blk_attach(VMID, qid, self.blockdev(), **kw)
        finally:
            TB.stat.S_ISBLK = real

    def test_attach_sends_fd_and_takes_first_free_port(self):
        self.conf["devices"] = [{"id": "usbc0", "plugin": "tb-xhci", "bus": "qdev-tb0"}]
        port = self.attach(serial="DD0000000000001D", logical=512, physical=4096)
        self.assertEqual(port, "qdev-tb1")
        cmds = [c for c, _, _ in self.qmp.log]
        self.assertEqual(cmds.count("add-fd"), 1)
        add = next(x for x in self.qmp.log if x[0] == "add-fd")
        self.assertEqual(add[2], 1, "the fd goes with add-fd (SCM_RIGHTS)")
        self.assertEqual(add[1]["opaque"], "qdev-tb-blk:disk1")
        node = self.qmp.nodes["disk1-drive"]
        self.assertEqual(node["file"]["filename"], "/dev/fdset/0")
        self.assertTrue(node["file"]["cache"]["direct"])
        d = self.qmp.devices["disk1"]
        self.assertEqual((d["driver"], d["bus"], d["drive"]), ("virtio-blk-pci", "qdev-tb1", "disk1-drive"))
        self.assertEqual((d["logical_block_size"], d["physical_block_size"], d["num-queues"]), (512, 4096, 1))
        self.assertEqual(d["serial"], "DD0000000000001D")
        self.assertEqual(TB.blk_list(VMID), [{"id": "disk1", "port": "qdev-tb1", "ro": False}])

    def test_no_free_port(self):
        self.conf["devices"] = [{"id": f"d{i}", "plugin": "tb-pci", "bus": f"qdev-tb{i}"} for i in range(3)]
        self.attach("disk1")
        with self.assertRaises(TB.NoPort):
            self.attach("disk2")
        self.assertNotIn("disk2-drive", self.qmp.nodes)
        with self.assertRaises(TB.NoPort):
            self.attach("disk3", bus="qdev-tb3")

    def test_no_tb_bus(self):
        self.ports = []
        with self.assertRaises(TB.NoPort):
            self.attach()

    def test_arm64_macos_refused(self):
        self.vmcfg = {"arch": "aarch64", "machine": "virt", "tags": "macos"}
        Q.is_arm_virt, saved = (lambda cfg: True), Q.is_arm_virt
        try:
            with self.assertRaises(TB.NoPort):
                self.attach()
        finally:
            Q.is_arm_virt = saved

    def test_bad_arguments(self):
        for kw in ({"serial": "x" * 21}, {"serial": "has space"}, {"logical": 1000}, {"logical": 4096, "physical": 512}):
            with self.assertRaises(Q.QdevError, msg=str(kw)):
                self.attach(**kw)
        for qid in ("net0", "1disk", "qdev-tb2", "a" * 33):
            with self.assertRaises(Q.QdevError, msg=qid):
                self.attach(qid)
        self.assertEqual(self.qmp.fdsets, {})

    def test_device_add_failure_cleans_up(self):
        real = TB.power_slot
        def fail(*a, **k):
            raise Q.QdevError("the guest did not switch the slot on")
        TB.power_slot = fail
        try:
            with self.assertRaises(Q.QdevError):
                self.attach()
        finally:
            TB.power_slot = real
        self.assertEqual((self.qmp.nodes, self.qmp.fdsets, self.qmp.devices), ({}, {}, {}))

    def test_detach_frees_node_and_fd(self):
        self.attach()
        self.assertEqual(TB.blk_detach(VMID, "disk1"), "disk1: detached")
        self.assertIn(("device_del", {"id": "disk1"}), self.mon)
        self.assertEqual((self.qmp.nodes, self.qmp.fdsets, self.qmp.devices), ({}, {}, {}))
        self.assertEqual(TB.blk_list(VMID), [])

    def test_detach_guest_keeps_it(self):
        self.attach()
        saved = Q.mon_cmd
        def mon_cmd(vmid, cmd, **p):
            if cmd == "device_del":
                return {}                        # the guest does not release it
            return saved(vmid, cmd, **p)
        Q.mon_cmd = mon_cmd
        with self.assertRaises(Q.QdevError):
            TB.blk_detach(VMID, "disk1", timeout=1.0)
        self.assertIn("disk1-drive", self.qmp.nodes, "the node stays while the device is there")


if __name__ == "__main__":
    unittest.main(verbosity=2)
