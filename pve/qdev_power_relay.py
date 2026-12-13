#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""qdev-host-power-relay@VMID: PVE's Shutdown (and so its Reboot) reaches a guest that has no ACPI power button
(`qdevctl powerdown-policy VMID keys`).

PVE's Shutdown is QMP `system_powerdown` on the VM's own monitor. On a q35 VM that is the ACPI power button. On an
arm64 `virt` machine without ACPI (macOS booted by Ambrosia with a device tree) QEMU pulses the PL061 GPIO power key,
which macOS has no driver for: the guest never hears it and `qm shutdown` ends "got timeout". PVE's Reboot is the
same shutdown plus a start, so it fails the same way.

QEMU sends the POWERDOWN event on every QMP monitor whatever asked for it. With the policy `keys` the VM runs with
one more, dedicated QMP socket (/run/qdev-host/power-relay-VMID.qmp; PVE's own /run/qemu-server/VMID.qmp is never
connected to), and this relay answers each POWERDOWN by pressing a key combination in the guest through the VM's
v-aux keyboard function: one line "KEYS HOLD_MS" to that function's request FIFO /run/v-aux/keyboard-VMID.ctl. The
default combination, control+option+command+power, is macOS's own "quit all apps, then shut down": apps are asked
to quit (a document with unsaved changes asks), then macOS powers the VM off (PSCI SYSTEM_OFF), QEMU reports the
guest shutdown and PVE's task completes; a Reboot then starts the VM again (PVE's reboot request, `qm cleanup`).

The relay never forces anything: no key function reading the FIFO (no v-aux keyboard, or its process is down), a
paused VM, a guest that refuses (an app that will not quit) - PVE's own timeout and its "force stop" option decide,
as for any guest that ignores the power button. Other events (SHUTDOWN, RESET, ...) are logged and left alone.

The relay keeps running while the VM's policy is `keys` (/etc/qdev-host/vms/VMID.json "powerdown_policy"); with
another policy it exits once no QEMU serves its socket.

  qdev_power_relay.py VMID [--once]
Paths (tests): --sock-dir /run/qdev-host --ctl-dir /run/v-aux --conf-dir /etc/qdev-host/vms
"""
from __future__ import annotations
import argparse, errno, json, os, re, socket, stat, struct, sys, time
from pathlib import Path

SOCK_DIR = "/run/qdev-host"
CTL_DIR = "/run/v-aux"                   # v-aux keyboard function's request FIFO: keyboard-VMID.ctl (its ctl= option)
CONF_DIR = "/etc/qdev-host/vms"
DEFAULT_KEYS = "control+option+command+power"
DEFAULT_HOLD_MS = 200
# what may go to the FIFO: v-aux's key-table function syntax (names, hid:PAGE:USAGE, KEY_*, joined by '+'); one
# token, so a config value can never add a second line or a second field. Matched with fullmatch (a '$' would let a
# trailing LF through and split the request into two records); every '+' joins two non-empty elements.
KEYS_RE = re.compile(r"[A-Za-z0-9_:-]+(?:\+[A-Za-z0-9_:-]+)*")
KEYS_MAX = 120


def relay_socket(vmid: int, sock_dir: str = SOCK_DIR) -> Path:
    return Path(sock_dir) / f"power-relay-{vmid}.qmp"


def ctl_fifo(vmid: int, ctl_dir: str = CTL_DIR) -> Path:
    return Path(ctl_dir) / f"keyboard-{vmid}.ctl"


def peer_pid(s: socket.socket) -> int | None:
    try:
        pid, _uid, _gid = struct.unpack("3i", s.getsockopt(socket.SOL_SOCKET, socket.SO_PEERCRED, struct.calcsize("3i")))
        return pid or None
    except OSError:
        return None


class Relay:
    def __init__(self, vmid: int, sock_dir=SOCK_DIR, ctl_dir=CTL_DIR, conf_dir=CONF_DIR, poll_s: float = 1.0, out=None):
        self.vmid = int(vmid)
        self.sock = relay_socket(self.vmid, sock_dir)
        self.fifo = ctl_fifo(self.vmid, ctl_dir)
        self.conf_dir = Path(conf_dir)
        self.poll_s = poll_s
        self.out = out or sys.stdout

    def log(self, msg: str) -> None:
        print(f"{time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())} VM {self.vmid}: {msg}", file=self.out, flush=True)

    # ---------------------------------------------------------------- config
    def conf(self) -> dict:
        try:
            return json.loads((self.conf_dir / f"{self.vmid}.json").read_text())
        except (OSError, ValueError):
            return {}

    def policy(self) -> str:
        return self.conf().get("powerdown_policy", "none")

    def keys(self) -> tuple[str | None, int]:
        """The combination and hold time to press; (None, 0) when the config holds something that is not one."""
        c = self.conf()
        keys = c.get("powerdown_keys") or DEFAULT_KEYS
        hold = c.get("powerdown_hold_ms", DEFAULT_HOLD_MS)
        if not isinstance(keys, str) or len(keys) > KEYS_MAX or not KEYS_RE.fullmatch(keys):
            return None, 0
        if not isinstance(hold, int) or isinstance(hold, bool) or not 0 <= hold <= 10000:
            return None, 0
        return keys, hold

    # ---------------------------------------------------------------- delivery
    def deliver(self) -> str:
        """One line to the keyboard function's FIFO. Never blocks: no reader is reported, not waited for."""
        keys, hold = self.keys()
        if keys is None:
            self.log("POWERDOWN: powerdown_keys/powerdown_hold_ms in the VM's qdev-host config are not a key "
                     "combination (letters, digits, _ : + -; hold 0..10000 ms): nothing pressed")
            return "bad-config"
        try:
            st = os.lstat(self.fifo)
        except FileNotFoundError:
            self.log(f"POWERDOWN: no v-aux keyboard function for this VM ({self.fifo} does not exist): nothing pressed")
            return "no-fifo"
        except OSError as e:
            self.log(f"POWERDOWN: {self.fifo}: {e.strerror}: nothing pressed")
            return "no-fifo"
        if not stat.S_ISFIFO(st.st_mode):
            self.log(f"POWERDOWN: {self.fifo} is not a FIFO: nothing pressed")
            return "not-fifo"
        try:
            fd = os.open(self.fifo, os.O_WRONLY | os.O_NONBLOCK | os.O_CLOEXEC | os.O_NOFOLLOW)
        except OSError as e:
            if e.errno == errno.ENXIO:
                self.log(f"POWERDOWN: nobody reads {self.fifo} (the VM's v-aux keyboard process is not running): "
                         "nothing pressed")
                return "no-reader"
            self.log(f"POWERDOWN: {self.fifo}: {e.strerror}: nothing pressed")
            return "open-failed"
        line = f"{keys} {hold}\n".encode()
        if line.count(b"\n") != 1 or b"\r" in line or line.count(b" ") != 1:     # exactly one record of two fields
            os.close(fd)
            self.log("POWERDOWN: the request would not be one record: nothing pressed")
            return "bad-config"
        try:
            n = os.write(fd, line)
        except OSError as e:
            self.log(f"POWERDOWN: writing {self.fifo}: {e.strerror}: nothing pressed")
            return "write-failed"
        finally:
            os.close(fd)
        if n != len(line):
            self.log(f"POWERDOWN: short write to {self.fifo} ({n} of {len(line)} bytes)")
            return "write-failed"
        # The writer knows only that the record is in the FIFO. Whether v-aux accepts it is in v-aux's own log; that the
        # guest acted on it is QEMU's SHUTDOWN event (logged below) and PVE's task result.
        self.log(f"POWERDOWN -> queued: sent \"{keys} {hold}\" to {self.fifo} (one record: combination {keys}, "
                 f"hold {hold} ms); v-aux's log has its outcome, QEMU's SHUTDOWN the guest's")
        return "queued"

    # ---------------------------------------------------------------- QMP
    def connect(self) -> socket.socket | None:
        if not self.sock.exists():
            return None
        s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        try:
            s.settimeout(10)
            s.connect(str(self.sock))
        except OSError:
            s.close()
            return None
        return s

    def session(self, s: socket.socket) -> list[str]:
        """Serve one QEMU process until its socket closes. Returns the delivery result of every POWERDOWN."""
        pid = peer_pid(s)
        f = s.makefile("r", encoding="utf-8", errors="replace", newline="\n")
        greeting = f.readline()
        if '"QMP"' not in greeting:
            self.log(f"no QMP greeting on {self.sock}: {greeting.strip()[:120]!r}")
            return []
        s.sendall(b'{"execute": "qmp_capabilities"}\n')
        s.settimeout(None)
        self.log(f"connected to QEMU pid {pid} on {self.sock}")
        results = []
        for line in f:
            try:
                obj = json.loads(line)
            except ValueError:
                continue
            ev = obj.get("event")
            if ev == "POWERDOWN":
                if self.policy() == "keys":
                    results.append(self.deliver())
                else:
                    self.log("POWERDOWN: powerdown policy is no longer keys: nothing pressed")
                    results.append("policy-off")
            elif ev == "SHUTDOWN":
                data = obj.get("data") or {}
                self.log(f"SHUTDOWN reason={data.get('reason')} guest={data.get('guest')}")
        self.log(f"QEMU pid {pid} closed its QMP socket")
        return results

    # ---------------------------------------------------------------- main loop
    def run(self, once: bool = False) -> int:
        self.sock.parent.mkdir(parents=True, exist_ok=True)
        self.log(f"relay up: socket {self.sock}, keyboard FIFO {self.fifo}, policy {self.policy()}")
        while True:
            s = self.connect()
            if s is None:
                if self.policy() != "keys":
                    self.log("powerdown policy is not keys and no QEMU serves the relay socket: exiting")
                    return 0
                time.sleep(self.poll_s)
                continue
            try:
                results = self.session(s)
            finally:
                s.close()
            if once and results:
                return 0


def main(argv=None) -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("vmid", type=int)
    p.add_argument("--once", action="store_true", help="return after the first QEMU process that sent a POWERDOWN")
    p.add_argument("--poll-s", type=float, default=1.0)
    p.add_argument("--sock-dir", default=SOCK_DIR)
    p.add_argument("--ctl-dir", default=CTL_DIR)
    p.add_argument("--conf-dir", default=CONF_DIR)
    a = p.parse_args(argv)
    return Relay(a.vmid, a.sock_dir, a.ctl_dir, a.conf_dir, a.poll_s).run(once=a.once)


if __name__ == "__main__":
    sys.exit(main())
