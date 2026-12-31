#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Proxmox VE integration library for qdev-host.

Everything here uses stock PVE tooling only: `qm` for VM config edits, the
node's own PVE::QemuServer::Monitor (mon_cmd) for QMP, systemd for the device
processes, and the standard guest hookscript mechanism for VM start/stop.
"""
from __future__ import annotations
import json, os, re, shlex, shutil, socket, subprocess, sys, time
from pathlib import Path

CONF_DIR = Path("/etc/qdev-host/vms")
UNIT_DIR = Path("/etc/qdev-host/units")
RUN_DIR = Path("/run/qdev-host")
STATE_DIR = Path("/var/lib/qdev-host")
SHM_DIR = Path("/dev/shm")
PLUGIN_DIR = Path("/usr/lib/qdev-host/plugins")
SHARE_DIR = Path("/usr/share/qdev-host")
HOOK_SRC = SHARE_DIR / "pve" / "qdev-host-hook.pl"
HOOK_NAME = "qdev-host-hook.pl"
PORT_ID = "qdev-rp0"
QSM_BUS = "/run/qsm-pve-direct/{vmid}/qemu-display1.bus"
VUG_BINARY = Path("/usr/lib/kvm/vhost-user-gpu")   # QEMU's own out-of-process virtio-gpu, in pve-qemu-kvm
SHARED_MEM_ID = "qdev-mem"
QSM_GPU_ID = "qsm-direct-gpu"                     # the in-process GPU of QSM Direct's Display1 VirGL profile
DRM_SYSFS = Path("/sys/class/drm")

# Plugins that are not a qdev-host .so: their device process is another program.
BUILTIN_PLUGINS: dict[str, dict] = {
    "virgl-gpu": {
        "kind": "vhost-user-gpu",
        "title": "VirGL 3D GPU (QEMU vhost-user-gpu)",
        "description": ("A virtio-gpu with VirGL 3D acceleration whose rendering runs in its own process, "
                        "QEMU's vhost-user-gpu on a render node of this node. The VM's own D-Bus display "
                        "shows it (QSM Direct). Present from the next VM start; needs shared guest memory, "
                        "which qdev-host adds unless the VM has hugepages or a virtiofs device."),
        "fields": {"kms": False, "display": False, "persistent": False},
        "args": [
            {"name": "render", "label": "Render node", "type": "render", "default": "",
             "hint": "empty: the first render node of this node"},
            {"name": "display", "label": "Display", "type": "choice", "default": "primary",
             "choices": [["primary", "Primary display (virtio-gpu, no VGA)"],
                         ["vga", "Primary display, VGA-compatible (vhost-user-vga)"],
                         ["secondary", "Additional GPU next to the VM's display"]],
             # devices saved before 0.5.5 carry vga=1|0
             "legacy": {"name": "vga", "map": {"1": "vga", "0": "secondary"}},
             "hint": "primary: the VM's only display (vhost-user-gpu-pci); it replaces the VM's own display "
                     "device and QSM's in-process VirGL GPU until it is removed. The firmware screen needs "
                     "OVMF (SeaBIOS shows nothing until the guest's driver). vga: the same with a VGA part "
                     "(vhost-user-vga), for guests or firmware that need one; QEMU 11 crashes when such a "
                     "guest reboots while a console is open. secondary: next to the VM's own display, "
                     "which stays the one the console shows"},
            {"name": "outputs", "label": "Outputs", "type": "int", "default": 1, "min": 1, "max": 4},
            {"name": "xres", "label": "Width", "type": "int", "default": 1280, "min": 640, "max": 7680},
            {"name": "yres", "label": "Height", "type": "int", "default": 800, "min": 480, "max": 4320},
        ],
    },
    # QEMU's own devices on the TB bus (pve/qdev_tb.py); "dialog" names the PVE dialog that adds them,
    # so the qdev-host Device dialog does not offer them (it still edits a USB controller's ports)
    "tb-xhci": {
        "kind": "tb", "dialog": "usb",
        "title": "USB controller on the TB bus (qemu-xhci)",
        "description": ("QEMU's USB 3 controller on a hot-plug port of the VM's TB bus, a PCIe root port with "
                        "Thunderbolt ACPI properties. USB devices of this node are then added to it "
                        "(Add > USB Device, Bus) and removed while the VM runs, also for guests such as "
                        "macOS that do not take PVE's own USB hot-plug."),
        "fields": {"kms": False, "display": False, "persistent": False},
        "args": [{"name": "ports", "label": "Ports", "type": "int", "default": 8, "min": 1, "max": 15,
                  "hint": "USB 2 and USB 3 ports, each"}],
    },
    "tb-pci": {"kind": "tb", "dialog": "pci", "title": "PCI Device on the TB bus", "description": "",
               "fields": {"kms": False, "display": False, "persistent": False}, "args": []},
    "tb-net": {"kind": "tb", "dialog": "net", "title": "Network Device on the TB bus", "description": "",
               "fields": {"kms": False, "display": False, "persistent": False}, "args": []},
    "tb-usb": {"kind": "tb", "dialog": "usb", "title": "USB Device on the TB bus", "description": "",
               "fields": {"kms": False, "display": False, "persistent": False}, "args": []},
}

def plugin_kind(plugin: str) -> str:
    return BUILTIN_PLUGINS.get(plugin, {}).get("kind", "vfio-user")

def dev_kind(dev: dict) -> str:
    return plugin_kind(dev["plugin"])

# Sidecar keys a plugin's NAME.json may carry besides title/description/args:
#   "fields": {"display": false, "kms": false, "persistent": false} - dialog fields the device does not use
#   "shared_memory": true - the plugin reaches guest memory directly (DMA, queues in guest RAM): qdevctl
#       shares the VM's memory as it does for its GPUs, unless PVE or the VM's args already do
#   "env": {"NAME": "value"} - environment of the device's process; {vmid} and {id} are replaced
# Defaults for plugins whose sidecar does not carry the keys yet (the sidecar's own keys win).
# uniq-vgpu has none: its VMs keep the environment they were set up with.
PLUGIN_DEFAULTS = {
    "v-airport": {"fields": {"display": False, "kms": False}, "shared_memory": True},
    "v-aux": {"fields": {"display": False, "kms": False}, "shared_memory": True},
    # the mapper bridge uniq-vgpu opens without PVG_MAPPER_BRIDGE_SHM: the video device of the same VM meets
    # the GPU there (a VM-scoped name needs the same "env" in both sidecars, e.g. /uniqvgpu-{vmid}-mapper)
    "apple-videotoolbox": {"fields": {"display": False, "kms": False}, "shared_memory": True,
                           "env": {"PVG_MAPPER_BRIDGE_SHM": "/pvg-mapper-bridge"}},
}
PLUGIN_FIELDS = ("kms", "display", "persistent")
ON_OFF = [["", "plugin default"], ["on", "on"], ["off", "off"]]
# Arguments a plugin takes that an installed sidecar may not describe (a sidecar shipped with another package, or an
# older one): the dialog shows them after the sidecar's own.  All are empty by default, and an empty one is not passed.
PLUGIN_ARGS = {
    "uniq-vgpu": [
        {"name": "xres", "label": "Width", "type": "int", "min": 1, "max": 65535},
        {"name": "yres", "label": "Height", "type": "int", "min": 1, "max": 65535},
        {"name": "vram_size_mb", "label": "VRAM (MiB)", "type": "int", "min": 1, "alias": ["vram"]},
        {"name": "gpu", "label": "Host GPU", "type": "string",
         "hint": "PCI address or UUID of the GPU that renders; empty: the first one"},
        {"name": "device-id", "label": "PCI device ID", "type": "string", "alias": ["x-pci-device-id"]},
        {"name": "vendor-id", "label": "PCI vendor ID", "type": "string", "alias": ["x-pci-vendor-id"]},
        {"name": "fw-device-id", "label": "Firmware PCI device ID", "type": "string"},
        {"name": "fw-vendor-id", "label": "Firmware PCI vendor ID", "type": "string"},
        {"name": "guest-page-shift", "label": "Guest page size", "type": "choice",
         "choices": [["", "plugin default"], ["12", "4 KiB (x86-64 guest)"], ["14", "16 KiB (arm64 guest)"]]},
        {"name": "irq", "label": "Interrupts", "type": "choice",
         "choices": [["", "plugin default"], ["msi", "MSI"], ["intx", "INTx"], ["auto", "MSI, INTx until the guest enables it"]]},
        {"name": "display-ppi", "label": "Display density (ppi)", "type": "int", "min": 1,
         "hint": "pixels per inch of the guest's display; an arm64 macOS guest takes its native mode from it"},
        {"name": "display-modes", "label": "Display modes", "type": "choice",
         "choices": [["", "plugin default"], ["follow", "follow the console's size"], ["fixed", "fixed"]]},
        {"name": "panel-modes", "label": "Modes of the KMS monitor", "type": "choice", "choices": ON_OFF,
         "hint": "on: the guest gets the mode list of the monitor in KMS output"},
        {"name": "display-ports", "label": "Display ports", "type": "int", "min": 1, "max": 16,
         "hint": "set by qdev-host itself when the VM has extra host displays"},
        {"name": "vsync", "label": "VSync", "type": "choice", "choices": ON_OFF},
        {"name": "direct_scanout", "label": "Direct scanout", "type": "choice", "choices": ON_OFF},
        {"name": "scaler-sock", "label": "Scaler socket", "type": "path"},
        {"name": "spirv_cache_dir", "label": "Shader cache", "type": "path"},
        {"name": "exit-on-disconnect", "label": "Exit when QEMU leaves", "type": "choice", "choices": ON_OFF},
        {"name": "log", "label": "Device log", "type": "choice",
         "choices": [["", "plugin default"], ["stderr", "stderr"], ["host", "qdev-host's log"]]},
        {"name": "debug", "label": "Debug level", "type": "int", "min": 0},
    ],
}
# arguments whose value may be a comma separated list (dev=A,B); a sidecar says so with "list": true
PLUGIN_LIST_ARGS = {"v-aux": ("dev",)}
ENV_NAME_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")

def plugin_meta(plugin: str) -> dict:
    """A .so plugin's sidecar NAME.json over PLUGIN_DEFAULTS ({} for built-in plugins)."""
    if plugin in BUILTIN_PLUGINS:
        return {}
    meta = {}
    side = PLUGIN_DIR / f"{plugin}.json"
    if side.exists():
        try:
            meta = json.loads(side.read_text())
        except ValueError:
            meta = {}
    if not isinstance(meta, dict):
        meta = {}
    return {**PLUGIN_DEFAULTS.get(plugin, {}), **meta}

def plugin_fields(plugin: str) -> dict:
    """The dialog fields a plugin's devices use."""
    if plugin in BUILTIN_PLUGINS:
        return dict(BUILTIN_PLUGINS[plugin]["fields"])
    own = plugin_meta(plugin).get("fields") or {}
    return {k: bool(own.get(k, True)) for k in PLUGIN_FIELDS}

def clamp_to_fields(dev: dict) -> None:
    """Drop the settings of fields the plugin does not use (the dialog does not send hidden fields)."""
    f = plugin_fields(dev["plugin"])
    if not f["display"]:
        dev["display"] = False
    if not f["kms"]:
        dev["kms"] = None
    if not f["persistent"]:
        dev["persistent"] = False

def needs_shared_memory(dev: dict) -> bool:
    return dev_kind(dev) == "vhost-user-gpu" or (dev_kind(dev) == "vfio-user"
                                                 and bool(plugin_meta(dev["plugin"]).get("shared_memory")))

def plugin_env(vmid: int, dev: dict) -> dict[str, str]:
    env = plugin_meta(dev["plugin"]).get("env") or {}
    out = {}
    for k, v in (env.items() if isinstance(env, dict) else []):
        v = str(v).replace("{vmid}", str(vmid)).replace("{id}", dev["id"])
        if ENV_NAME_RE.match(k) and k != "QDEV_ARGS" and "\n" not in v:
            out[k] = v
    return out

def plugin_available(plugin: str) -> bool:
    if plugin_kind(plugin) == "tb":
        return True
    if plugin in BUILTIN_PLUGINS:
        return VUG_BINARY.exists()
    return (PLUGIN_DIR / f"{plugin}.so").exists()

def plugin_args(plugin: str, meta: dict) -> list[dict]:
    """The dialog's arguments: the sidecar's, then the known ones it does not describe."""
    own = [a for a in (meta.get("args") or []) if isinstance(a, dict) and a.get("name")]
    names = {a["name"] for a in own}
    return own + [{**a, "more": bool(own)} for a in PLUGIN_ARGS.get(plugin, []) if not names & {a["name"], *a.get("alias", [])}]

def list_args(plugin: str) -> set[str]:
    own = plugin_meta(plugin).get("args") or []
    return {*PLUGIN_LIST_ARGS.get(plugin, ()), *(a.get("name") for a in own if isinstance(a, dict) and a.get("list"))}

def args_well_formed(plugin: str, args: str) -> bool:
    """key=value pairs; a part without '=' only continues the value of a list argument."""
    lists, key = list_args(plugin), None
    for part in args.split(","):
        name, eq, _ = part.partition("=")
        if eq:
            if not name:
                return False
            key = name
        elif not part or key not in lists:
            return False
    return True

def parse_args(args: str) -> dict[str, str]:
    out = {}
    for kv in (args or "").split(","):
        if kv:
            k, _, v = kv.partition("=")
            out[k] = v
    return out

class QdevError(Exception):
    pass

class QdevNoReplyError(QdevError):
    """A control command failed after the client connected (a send error, a timeout, the peer gone): the command may
    have reached qdev-host, so its effect is unknown (D-L165-RECOVERY-FLAG r3: device_reload rolls back)."""

def log(msg: str) -> None:
    print(f"qdevctl: {msg}", file=sys.stderr)

def run(cmd: list[str], check: bool = True, quiet: bool = False) -> subprocess.CompletedProcess:
    r = subprocess.run(cmd, capture_output=True, text=True)
    if check and r.returncode != 0:
        # drop PVE's storage-plugin deprecation chatter, keep the real reason
        err = "\n".join(l for l in (r.stderr.strip() or r.stdout.strip()).splitlines()
                         if "older storage API" not in l)
        raise QdevError(f"{' '.join(shlex.quote(c) for c in cmd)} failed: {err}")
    return r

# ------------------------------------------------------------------ config
def conf_path(vmid: int) -> Path:
    return CONF_DIR / f"{vmid}.json"

def load_conf(vmid: int) -> dict:
    p = conf_path(vmid)
    if not p.exists():
        return {"vmid": vmid, "devices": [], "port_addr": "0x08", "previous_hookscript": None}
    return json.loads(p.read_text())

def save_conf(conf: dict) -> None:
    CONF_DIR.mkdir(parents=True, exist_ok=True)
    p = conf_path(conf["vmid"])
    tmp = p.with_suffix(".tmp")
    tmp.write_text(json.dumps(conf, indent=2) + "\n")
    tmp.chmod(0o640)
    os.replace(tmp, p)

def find_device(conf: dict, dev_id: str) -> dict | None:
    for d in conf["devices"]:
        if d["id"] == dev_id:
            return d
    return None

# ---------------------------------------------------------------- PVE: qm
def vm_config(vmid: int) -> dict[str, str]:
    r = run(["qm", "config", str(vmid)])
    out = {}
    for line in r.stdout.splitlines():
        if ":" in line and not line.startswith(" "):
            k, v = line.split(":", 1)
            out[k.strip()] = v.strip()
    return out

def unreadable_settings(vmid: int, stderr: str) -> list[str]:
    """Keys `qm config` could not parse in this VM's own config.  Warnings about
    other files (a storage plugin's storage.cfg properties, say) do not count."""
    pattern = re.compile(rf"^vm {vmid} - unable to parse value of '([^']+)'", re.M)
    return sorted(set(pattern.findall(stderr)))

def check_editable(vmid: int) -> None:
    """Refuse to save a config this node's qemu-server cannot fully read.

    `qm set` writes back only the settings it parsed, so a key from another
    qemu-server build (dbus-display of the QSM native preview, say) would be
    dropped silently by any change qdev-host makes."""
    keys = unreadable_settings(vmid, run(["qm", "config", str(vmid)]).stderr)
    if keys:
        raise QdevError(f"VM {vmid} has settings this node's qemu-server cannot read ({', '.join(keys)}); "
                        "saving its configuration would drop them, so qdev-host leaves the VM unchanged")

def read_vm_config(vmid: int) -> dict[str, str]:
    """The VM's config as `qm config` prints it (pending changes applied), read
    from pmxcfs without starting qm, which costs about 0.6 s of perl per call.
    For the panel's frequent reads; changes still go through qm."""
    try:
        text = Path(f"/etc/pve/qemu-server/{vmid}.conf").read_text()
    except (OSError, UnicodeDecodeError):
        return vm_config(vmid)
    current: dict[str, str] = {}
    pending: dict[str, str] = {}
    section: dict[str, str] | None = current
    for line in text.splitlines():
        if line.startswith("["):
            section = pending if line.strip() == "[PENDING]" else None  # snapshots are not the VM's config
            continue
        if section is None or line.startswith("#") or ":" not in line:
            continue
        k, v = line.split(":", 1)
        section[k.strip()] = v.strip()
    deleted = pending.pop("delete", "")
    current.update(pending)
    for key in deleted.split(","):
        current.pop(key.strip().lstrip("!"), None)
    return current

def vm_running(vmid: int) -> bool:
    """`qm status` = running, checked as qemu-server's vm_running_locally does:
    the pid file names a live, non-zombie process started with that pid file."""
    pidfile = f"/var/run/qemu-server/{vmid}.pid"
    try:
        pid = int(Path(pidfile).read_text().strip())
        args = Path(f"/proc/{pid}/cmdline").read_bytes().split(b"\0")
        stat = Path(f"/proc/{pid}/stat").read_text()
    except (OSError, ValueError):
        return False
    try:
        i = args.index(b"-pidfile")
    except ValueError:
        return False
    if i + 1 >= len(args) or args[i + 1].decode(errors="replace") != pidfile:
        return False
    state = stat.rsplit(")", 1)[-1].split()
    return bool(state) and state[0] != "Z"

def qm_set(vmid: int, key: str, value: str | None) -> None:
    if value is None or value == "":
        run(["qm", "set", str(vmid), "--delete", key])
    else:
        run(["qm", "set", str(vmid), f"--{key}", value])

# ------------------------------------------------------------ root port
def port_device_arg(addr: str) -> str:
    # a root port of our own with reserved windows: hot-plugged BARs of tens of MiB need them
    return (f"-device pcie-root-port,id={PORT_ID},bus=pcie.0,addr={addr},chassis=60,slot=60,port=60,"
            f"pref64-reserve=256M,mem-reserve=16M")

def ensure_port_in_args(vmid: int, cfg: dict[str, str], addr: str) -> bool:
    """Add our root port to the VM's `args`. Returns True if the config changed."""
    args = cfg.get("args", "")
    if f"id={PORT_ID}" in args:
        return False
    new = (args + " " + port_device_arg(addr)).strip()
    qm_set(vmid, "args", new)
    return True

def remove_port_from_args(vmid: int, cfg: dict[str, str]) -> None:
    args = cfg.get("args", "")
    if f"id={PORT_ID}" not in args:
        return
    parts = args.split(" -device ")
    kept = [p for p in parts if f"id={PORT_ID}" not in p]
    new = " -device ".join(kept).strip()
    qm_set(vmid, "args", new if new else None)

# ------------------------------------------------------------- hookscript
def snippets_dir() -> Path:
    """Directory of the first storage with `snippets` content (usually local)."""
    try:
        text = Path("/etc/pve/storage.cfg").read_text()
    except FileNotFoundError:
        # PVE's built-in default when the file was never written: no snippets content
        text = "dir: local\n\tpath /var/lib/vz\n\tcontent iso,vztmpl,backup\n"
    name = path = None; content = ""
    for line in text.splitlines() + ["dir: __end__"]:
        if re.match(r"^\w+:", line):
            if name and path and "snippets" in content:
                return Path(path) / "snippets", name
            name = line.split(":", 1)[1].strip(); path = None; content = ""
            if not line.startswith("dir:"):
                name = None
        elif name:
            s = line.strip()
            if s.startswith("path "): path = s.split(None, 1)[1]
            if s.startswith("content "): content = s.split(None, 1)[1]
    raise QdevError("no directory storage with 'snippets' content (enable it on 'local' in Datacenter > Storage)")

def ensure_hookscript(vmid: int, cfg: dict[str, str], conf: dict) -> None:
    d, storage = snippets_dir()
    d.mkdir(parents=True, exist_ok=True)
    dst = d / HOOK_NAME
    if not dst.exists() or dst.read_bytes() != HOOK_SRC.read_bytes():
        shutil.copyfile(HOOK_SRC, dst)
    dst.chmod(0o755)
    want = f"{storage}:snippets/{HOOK_NAME}"
    cur = cfg.get("hookscript")
    if cur == want:
        return
    if cur:
        # remember the VM's own hookscript so ours can chain it
        vol = run(["pvesm", "path", cur]).stdout.strip()
        conf["previous_hookscript"] = vol
        log(f"VM {vmid} already had hookscript {cur}; it will be chained after ours")
    qm_set(vmid, "hookscript", want)

def restore_hookscript(vmid: int, conf: dict) -> None:
    prev = conf.get("previous_hookscript")
    if prev:
        # map the path back to a volume id if it lives in a snippets dir
        d, storage = snippets_dir()
        p = Path(prev)
        qm_set(vmid, "hookscript", f"{storage}:snippets/{p.name}" if p.parent == d else None)
    else:
        qm_set(vmid, "hookscript", None)

# ------------------------------------------------------------- monitor
PERL = r'''
use strict; use warnings; use JSON::PP; use PVE::QemuServer::Monitor;
my ($vmid, $cmd, $json) = @ARGV;
my $params = decode_json($json);
my $res = eval { PVE::QemuServer::Monitor::mon_cmd($vmid, $cmd, %$params) };
if ($@) { print STDERR $@; exit 1; }
print JSON::PP->new->canonical->encode({ result => $res });
'''

def mon_cmd(vmid: int, cmd: str, **params):
    r = subprocess.run(["perl", "-e", PERL, str(vmid), cmd, json.dumps(params)], capture_output=True, text=True)
    if r.returncode != 0:
        raise QdevError(f"{cmd}: {r.stderr.strip()}")
    return json.loads(r.stdout)["result"]

def pci_devices(vmid: int) -> list[dict]:
    out = []
    def walk(devs, busnum, parent):
        for d in devs:
            out.append({"bus": busnum, "slot": d["slot"], "qdev_id": d.get("qdev_id", ""), "parent": parent,
                        "vendor": d["id"]["vendor"], "device": d["id"]["device"]})
            br = d.get("pci_bridge")
            if br and br.get("devices"):
                # PciBusInfo.number is the bridge's primary bus; children live on `secondary`
                walk(br["devices"], br["bus"].get("secondary", br["bus"]["number"]), d.get("qdev_id", ""))
    for root in mon_cmd(vmid, "query-pci"):
        walk(root["devices"], root["bus"], "")
    return out

def device_present(vmid: int, dev_id: str) -> bool:
    return any(d["qdev_id"] == dev_id for d in pci_devices(vmid))

def bus_present(vmid: int, bus: str) -> bool:
    return any(d["qdev_id"] == bus for d in pci_devices(vmid))

def device_add(vmid: int, dev: dict, sock: Path) -> None:
    mon_cmd(vmid, "device_add", driver="vfio-user-pci", id=dev["id"], bus=dev["bus"],
            socket={"type": "unix", "path": str(sock)})

# Stock QEMU (vfio-user client since 10.1, still in 11.x and master 2026-11) aborts when it frees a hot-unplugged
# vfio-user-pci device that exposes MSI-X: QOM finalizes the device's memory regions first, then
# vfio_user_pci_finalize -> vfio_user_msix_teardown deletes the already-unlinked PBA region again
# (system/memory.c memory_region_del_subregion: Assertion `subregion->container == mr' failed; the VM dies).
# Upstream fix, not merged: https://patchew.org/QEMU/20251010-vfio-v1-1-d7a6056539b7@rsg.ci.i.u-tokyo.ac.jp
# The device carries that region as the QOM child "VFIO MSIX PBA[0]" exactly when the teardown will run
# (vfio_user_msix_setup), so its presence is the guard: no live device_del for such a device.
VFIO_USER_MSIX_PBA_CHILD = "VFIO MSIX PBA["
VFIO_USER_MSIX_UPSTREAM_FIX = "https://patchew.org/QEMU/20251010-vfio-v1-1-d7a6056539b7@rsg.ci.i.u-tokyo.ac.jp"

def vfio_user_msix_unplug_aborts(vmid: int, dev_id: str) -> bool:
    """True when QMP device_del of DEV_ID would abort the running QEMU (vfio-user MSI-X teardown bug)."""
    try:
        props = mon_cmd(vmid, "qom-list", path=f"/machine/peripheral/{dev_id}")
    except QdevError:
        return False
    return any(p.get("name", "").startswith(VFIO_USER_MSIX_PBA_CHILD) for p in props)

def refuse_live_unplug(vmid: int, dev_id: str) -> None:
    """Raise instead of letting a QMP device_del of DEV_ID abort the running QEMU."""
    if vfio_user_msix_unplug_aborts(vmid, dev_id):
        raise QdevError(f"{dev_id}: not removed from the running VM {vmid}: the device exposes MSI-X over vfio-user, "
                        "and this QEMU aborts when it frees such a device after a hot-unplug (vfio-user MSI-X "
                        "teardown bug, memory_region_del_subregion assertion; upstream fix not merged: "
                        f"{VFIO_USER_MSIX_UPSTREAM_FIX}). Shut down or stop the VM first, then remove the device")

def device_del(vmid: int, dev_id: str, timeout: float = 20.0) -> bool:
    if not device_present(vmid, dev_id):
        return True
    refuse_live_unplug(vmid, dev_id)
    mon_cmd(vmid, "device_del", id=dev_id)
    end = time.time() + timeout
    while time.time() < end:
        if not device_present(vmid, dev_id):
            return True
        time.sleep(0.5)
    return False

# --------------------------------------------------------------- systemd
def unit_name(vmid: int, dev_id: str, kind: str = "vfio-user") -> str:
    template = {"vhost-user-gpu": "qdev-host-vugpu", "display-sink": "qdev-host-disp"}.get(kind, "qdev-host-device")
    return f"{template}@{vmid}-{dev_id}.service"

def dev_unit(vmid: int, dev: dict) -> str:
    return unit_name(vmid, dev["id"], dev_kind(dev))

def unit_run_dir(vmid: int, dev_id: str) -> Path:
    return RUN_DIR / f"{vmid}-{dev_id}"

def device_socket(vmid: int, dev_id: str) -> Path:
    return unit_run_dir(vmid, dev_id) / "vfio.sock"

def device_display(vmid: int, dev_id: str) -> Path:
    return unit_run_dir(vmid, dev_id) / "display.sock"

def device_control(vmid: int, dev_id: str) -> Path:
    return unit_run_dir(vmid, dev_id) / "control.sock"

# ---------------------------------------------- qdev-host control socket client
def control_cmd(control_path, line: str, timeout: float = 5.0) -> str:
    """Send one command line to a qdev-host --control socket and return its one
    reply line (without the trailing newline). Raises QdevError on failure.
    D-L165-RECOVERY-FLAG r4 (REWORK 20261220T012941Z): qdev-host ends every reply with a newline (ctl_reply), so a
    reply is complete only with it: EOF before it (some bytes or none) is no reply, a QdevNoReplyError like a timeout
    after connecting, never the bytes received."""
    control_path = str(control_path)
    if not os.path.exists(control_path):
        raise QdevError(f"control socket not found: {control_path} "
                        "(the device process must be started with --control)")
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.settimeout(timeout)
    connected = False
    try:
        s.connect(control_path)
        connected = True   # from here on the command may reach qdev-host
        s.sendall((line.rstrip("\n") + "\n").encode())
        buf = b""
        while b"\n" not in buf:
            chunk = s.recv(4096)
            if not chunk:
                raise QdevNoReplyError(f"control socket {control_path}: the connection closed before a complete "
                                       f"reply line ({len(buf)} byte(s) without its newline)")
            buf += chunk
        # PATH-QUOTE r2 (audit REWORK 20261220T073327Z finding 2): only the framing newline is removed.  str.strip()
        # also removed Unicode whitespace that is part of the line, e.g. the U+00A0 that ends a reload target in
        # "ok reloaded PATH" (qdev-host reload_reply ends right after the path for a plain reload)
        return buf.decode(errors="replace").split("\n", 1)[0]
    except OSError as e:
        raise (QdevNoReplyError if connected else QdevError)(f"control socket {control_path}: {e}")
    finally:
        s.close()

def device_abi(control_path) -> str:
    """Report the device's FROZEN envelope/transport ABI version (warm-vs-reboot
    gate), plugin name and version. Reads it from the live device."""
    reply = control_cmd(control_path, "abi")
    if not reply.startswith("ok"):
        raise QdevError(f"device-abi: {reply}")
    return reply[len("ok"):].strip()

def device_swap(control_path, backing: str,
                reset=None, vmid: int = 0, dev_id: str = "") -> list[str]:
    """Warm-swap the device's VARIABLE backing in process (quiesce -> dlopen-swap
    -> resume) WITHOUT dropping the vfio-user process. `backing` is a backing
    tag (A/B/builtin:X) or a path to a backing .so. `reset` triggers the guest
    re-handshake that makes the swap visible to a live guest:
      None       - stage only (caller resets, or a later reset picks it up);
      "hotplug"  - QMP device_del + device_add of the vfio-user-pci (process
                   stays alive, backing persists); the guest re-enumerates and
                   re-handshakes. Needs vmid/dev_id.
    Returns progress lines."""
    out = []
    if reset == "hotplug" and vmid and dev_id and device_present(vmid, dev_id):
        refuse_live_unplug(vmid, dev_id)   # before the swap: nothing changes when the re-handshake is refused
    reply = control_cmd(control_path, f"swap {backing}")
    if not reply.startswith("ok"):
        raise QdevError(f"device-swap: {reply}")
    out.append(f"backing swapped in process: {reply[len('ok'):].strip()}")
    if reset == "hotplug":
        if not vmid or not dev_id:
            raise QdevError("device-swap --reset hotplug needs VMID and ID")
        dev = find_device(load_conf(vmid), dev_id)
        if not dev:
            raise QdevError(f"device {dev_id} not found in VM {vmid} config")
        if not device_del(vmid, dev_id):
            raise QdevError(f"device_del {dev_id} timed out")
        out.append(f"hot-unplugged {dev_id} (qdev-host process kept alive)")
        device_add(vmid, dev, device_socket(vmid, dev_id))
        out.append(f"hot-replugged {dev_id}: guest re-enumerates + re-handshakes")
    return out

def _report_path_byte_encoded(c: str) -> bool:
    """D-L165-PATH-QUOTE (option E): the bytes the plugin writes %XX in the report's path= value"""
    return c in "%'" or ord(c) <= 0x20 or ord(c) == 0x7f


def _decode_report_path(v: str) -> str:
    """D-L165-PATH-QUOTE (option E, coordinator GO 2026-12-20): the report's path= value is ONE token, the served
    file with '%', "'", every byte <= 0x20 and 0x7f written %XX (two upper-case hex digits) and every other byte
    literal (uniq-vgpu pvg_report_path_escape).  Decoded here.  Any other form - a '%' without two upper-case hex
    digits, an encoding of a byte written literally, an unencoded byte of that set - is not the producer's: an
    ambiguous report (QdevError), never a guessed path."""
    out = []
    i = 0
    while i < len(v):
        c = v[i]
        if c == "%":
            h = v[i + 1:i + 3]
            if len(h) != 2 or any(x not in "0123456789ABCDEF" for x in h) or \
                    not _report_path_byte_encoded(chr(int(h, 16))):
                raise QdevError(f"device-backend: ambiguous report: path= value {v!r} is not the report's encoding")
            out.append(chr(int(h, 16)))
            i += 3
            continue
        if _report_path_byte_encoded(c):
            raise QdevError(f"device-backend: ambiguous report: path= value {v!r} holds an unencoded {c!r}")
        out.append(c)
        i += 1
    return "".join(out)


def _rollback_target_unsendable(path: str) -> bool:
    """D-L165-PATH-QUOTE: the decoded rollback target cannot be sent as the reload verb's one argument: qdev-host
    splits the verb on " \\t" and a newline ends the command; the other control bytes and 0x7f are refused with them
    (fail closed), and U+FFFD means the reply's bytes were not UTF-8 (control_cmd decodes with errors="replace"), so
    the file name is not known"""
    return any(ord(c) <= 0x20 or ord(c) == 0x7f or c == "\ufffd" for c in path)


# PATH-QUOTE r3 (audit REWORK 20261220T074955Z): the producer's fixed text after the path= value (uniq-vgpu.c
# pvg_backend_report "... path=%s %s banner='%s' ...", the %s after it pvg-intx.c pvg_irq_line_irq_report
# "irq_msi_disabled_raises=%" PRIu64)
_REPORT_PATH_SUFFIX = re.compile(r" irq_msi_disabled_raises=[0-9]+ banner='")


def _report_path_field(s: str, start: int) -> str:
    """PATH-QUOTE r3 (audit REWORK 20261220T074955Z): the raw path= value of the report S, whose value starts at
    offset START: the text up to the LAST occurrence of the producer's fixed suffix " irq_msi_disabled_raises=<digits>
    banner='" (_REPORT_PATH_SUFFIX).  The producer encodes every space of the value (option E), so a value holding a
    raw space - whatever its later words look like ("/opt/Previous b=1", a duplicate of the real irq field) - is not
    its form; nor is a path= field without that suffix after it, or an empty value.  Each is an ambiguous report
    (QdevError), never a first word taken as the path.  Read up to the last suffix, a suffix text inside the quoted
    values (any banner) makes the value hold raw spaces: refused, fail closed."""
    last = None
    for last in _REPORT_PATH_SUFFIX.finditer(s, start):
        pass
    if last is None:
        raise QdevError("device-backend: ambiguous report: the path= field is not followed by the producer's "
                        "irq_msi_disabled_raises=<n> banner='...'")
    v = s[start:last.start()]
    if not v or " " in v:
        raise QdevError(f"device-backend: ambiguous report: the path= field {v!r} is empty or holds a raw space "
                        "(the producer encodes it)")
    return v


def _parse_backend_report(reply: str) -> dict:
    """Parse the qdev-host 'backend' reply ("ok key=value ... path=... banner='...'").

    D-L165-RECOVERY-FLAG r2 (REWORK 20261220T004043Z): the structured fields come from the report's structured
    prefix only: the tokens before the first one that begins with path= (its value is the recorded library path,
    unquoted, and may hold spaces, so no later word is a field) or holds a quote.  A field there twice raises
    QdevError (an ambiguous report: the health gate must not pick one).  "path" is the path= token's value (its first
    word, as before), "banner" the quoted banner (as before).
    r3 (REWORK 20261220T010202Z): the prefix boundary is found on the report's original tokens, and the banner (a
    diagnostic) is read independently: from the first banner=' that starts a token, to the end of the report less a
    final quote (as before).  A banner marker inside a token never shortens that token into a field.
    D-L165-PATH-QUOTE (option E): "path" is the path= token's value DECODED (_decode_report_path; a malformed one
    raises QdevError); "?" (no library, or one whose encoding exceeds the report's bound) gives no "path".  Tokens are
    split on the space alone, as the producer joins them and qdev-host's readers split them: str.split() would also
    split a literal non-ASCII space (U+00A0 ...) inside the path= value.
    r2 (audit REWORK 20261220T073327Z finding 1): the path= field is validated whole, to the next token boundary
    (r3: _report_path_field): a raw space inside it raises QdevError.  The reply is trimmed of spaces only.
    PATH-QUOTE r3 (audit REWORK 20261220T074955Z): the path= value runs to the producer's fixed suffix
    (_report_path_field), not to the next word that has a token form."""
    out = {}
    s = reply[len("ok"):].strip(" ") if reply.startswith("ok") else reply
    for m in re.finditer(r"[^ ]+", s):
        tok = m.group(0)
        if tok.startswith("path="):
            v = _report_path_field(s, m.start() + len("path="))
            if v != "?":
                out["path"] = _decode_report_path(v)
            break
        if "'" in tok:
            break
        if "=" in tok:
            k, _, v = tok.partition("=")
            if k in out:
                raise QdevError(f"device-backend: ambiguous report: the structured field {k} occurs twice")
            out[k] = v
    m = re.search(r"(?:^|\s)banner='", s)
    if m:
        tail = s[m.end():]
        out["banner"] = tail[:-1] if tail.endswith("'") else tail
    return out

def device_backend(control_path) -> dict:
    """Read the device's backend health/identity report (reload health-gate)."""
    reply = control_cmd(control_path, "backend")
    if not reply.startswith("ok"):
        raise QdevError(f"device-backend: {reply}")
    return _parse_backend_report(reply)

def _report_int(rep: dict, key: str) -> int:
    """A REQUIRED counter of a parsed backend report (one the health gate compares).  D-L165-RECOVERY-FLAG r4 (REWORK
    20261220T012941Z): absent, it is an ambiguous report, a QdevError (a failed health check after the reload), never
    a 0; a value that is not an integer raises QdevError"""
    if key not in rep:
        raise QdevError(f"device-backend: ambiguous report: the required field {key} is missing")
    v = rep[key]
    try:
        return int(v)
    except ValueError:
        raise QdevError(f"device-backend: the field {key}={v!r} is not an integer")

def _control_identity(control_path):
    """r4: the control socket file's identity (st_dev, st_ino, st_ctime_ns).  A qdev-host process unlinks the path
    and binds its own socket (qdev-host.c setup_control 3100), and sets its one plugin device up once (load_plugin,
    its setup call 713, runs once from main 4824; uniq-vgpu refuses a second device, uniq-vgpu.c 4974), so a
    restarted process, another device instance, has another identity; None if it cannot be read."""
    try:
        st = os.stat(str(control_path))
    except OSError:
        return None
    return (st.st_dev, st.st_ino, st.st_ctime_ns)

def _previous_library_serves(control_path, rep0: dict, prev_path, ident0) -> bool:
    """r4 (PIN-0, coordinator ruling 2026-12-20): after "err reload: <errno> (...)", is the device unchanged, i.e. the
    previous library serves as before the reload?  True only if ALL hold, on a report read now:
      (0) the same control socket as before the reload (_control_identity, taken after the read): the same process;
      (1) exactly one device_available=1 in the structured prefix (a duplicate raises in the parser);
      (2) path= equal to the rollback target;
      (3) reloads= equal to rep0's, both present and integers.  uniq-vgpu increments reload_count only at its RELOAD OK
          terminal (uniq-vgpu.c 7834, which returns 0); a refusal before any change and its own ROLLBACK OK (7786,
          which sets qmu_path back and returns the error) leave it, so a switch, even to new contents at the same
          path, changes it.
    Any read failure, timeout or ambiguity: False (the rollback, as before)."""
    try:
        rep = device_backend(control_path)
        same = ident0 is not None and _control_identity(control_path) == ident0
        return bool(same and prev_path and rep.get("device_available") == "1" and rep.get("path") == prev_path
                    and _report_int(rep, "reloads") == _report_int(rep0, "reloads"))
    except Exception:   # noqa: BLE001 - unreadable, refused, ambiguous or not an integer: the state is unknown
        return False

def _reload_acked(reply: str, path: str) -> bool:
    """r4: qdev-host's reload success reply for PATH, "ok reloaded PATH[ (reset)][ (recovery)][ (vCPUs ...)]"
    (reload_reply); any other line, a bare "ok" among them, is not a success"""
    head = f"ok reloaded {path}"
    return reply == head or reply.startswith(head + " ")

# D-L165-RECOVERY-FLAG r3 (coordinator ruling 2026-12-20): qdev-host's reload replies given before the plugin's reload
# is called (qdev-host.c at lane head 83eacb4).  They change nothing, so device_reload raises and does NOT roll back:
# after "busy" a rollback races the other reload (if it finished in between, PREV would go over it), and after the
# others it would reload the unchanged library (with --reset: a guest-visible reset for nothing).  Every other err
# reply ("err reload: <errno>" 2663, "... VM left paused" 2695: the plugin's reload ran) is rolled back, unless the
# plugin's report after it shows the previous library still serving (r4, device_reload).
_RELOAD_NO_CHANGE = (
    "err reload refused",                # 2876 unflushed hand-over, 2884 RELOAD-LIVE-REINIT, 2903 vCPUs running,
                                         # 2674 QMP stop failed (also the thread failure, 2718)
    "err reload busy",                   # 2896 another reload is in progress
    "err quiesce refused",               # 2648 <- reload_run 2636: the quiesce refused before v2.reload
    "err reload unsupported by plugin",  # 2833
    "err usage: reload",                 # 2834
    "err unknown command",               # 3045 the verb is not known
)

def device_reload(control_path, path: str, reset: bool = True,
                  expect_gpurestart: int = 0, rollback: bool = True,
                  allow_guest_gpu_loss: bool = False,
                  allow_unflushed: bool = False) -> list[str]:
    """In-process REAL-backend reload (v4): destroy the live backend Session and
    re-create it on the freshly loaded backend at `path`, re-adopting device
    state, with the vfio-user process kept alive (stock QEMU, device BOUND).

    SAME gates as device-swap plus the reload-specific ones:
      - ABI gate: the FROZEN envelope (abi_tag) must be unchanged across the
        reload (equal envelope => WARM; a change would require a guest reboot);
      - health gate: 0 new QMU [ERROR] lines; gpuRestart delta within
        `expect_gpurestart`; HandshakeGeneration must bump;
      - auto-rollback: on a failed reload or a failed health gate, reload the
        PREVIOUS backend (read from the pre-reload report) to restore the device.
    Returns progress lines; raises QdevError if the (post-rollback) device is
    not healthy.
    D-L165-RECOVERY-FLAG r3 (REWORK 20261220T010202Z): every exit after the reload command was sent goes through
    the rollback (the saved target, the original flags), except a qdev-host refusal, which changes nothing
    (_RELOAD_NO_CHANGE: refused, busy, quiesce refused, ...): a reload that got no reply (QdevNoReplyError), and a
    post-reload envelope or report
    that is unreadable, refused, ambiguous (a duplicate field) or not an integer, are FAILED health checks.  Before
    the reload, any such error raises QdevError and sends nothing.
    r4 (REWORK 20261220T012941Z): a reply cut off before its newline is no reply (control_cmd); a REQUIRED field
    (qmu_errors, gpu_restarts, and handshake_gen under --reset: the ones the gate compares) missing from a report is
    an ambiguous report (_report_int), so before the reload it raises and after it it is a failed health check; the
    rollback target (path=) is required when the rollback is; reloads and banner are only displayed (optional).  A
    reply other than "ok reloaded PATH ..." is not a success (_reload_acked), for the reload and for the rollback.
    PIN-0 (L162): after "err reload: <errno> (...)" (the plugin's reload ran and refused or failed; the errno does not
    name the outcome: uniq-vgpu's willSuspend refusal and scaler drain return -EBUSY before any change) the plugin's
    report decides (_previous_library_serves): the same process, exactly one device_available=1, path= the rollback
    target and reloads= unchanged (refused before any change, or the plugin's own ROLLBACK OK) -> raise, no rollback,
    since reloading the library that serves would hand its state over to itself again; any other state
    (device_available=0 among them) or an unreadable one -> the rollback."""
    out = []
    ident0 = _control_identity(control_path)   # the process the reload goes to (r4, _previous_library_serves)
    envelope_before = device_abi(control_path)
    rep0 = device_backend(control_path)
    prev_path = rep0.get("path")
    if rollback and not prev_path:
        raise QdevError("device-reload: the backend report names no library (path=): no rollback target; "
                        "nothing sent")
    if rollback and _rollback_target_unsendable(prev_path):
        # D-L165-PATH-QUOTE: the decoded file cannot be the reload verb's one argument (qdev-host splits the verb on
        # " \t"): a rollback to it would reload another path; refused before anything is sent, as a missing target
        raise QdevError(f"device-reload: the rollback target {prev_path!r} cannot be sent on the reload verb (a byte "
                        "<= 0x20 or 0x7f, or one the control reply did not carry as UTF-8); nothing sent")
    gen0 = _report_int(rep0, "handshake_gen") if reset else None   # compared only under --reset
    errs0 = _report_int(rep0, "qmu_errors")
    gpur0 = _report_int(rep0, "gpu_restarts")
    out.append(f"pre-reload: envelope={envelope_before.split()[0] if envelope_before else '?'} "
               f"reloads={rep0.get('reloads', '?')} handshake_gen={rep0.get('handshake_gen', '?')} "
               f"qmu_errors={errs0} prev={prev_path}")

    # qdev-host refuses a reload while a guest is attached (the re-created backend Session
    # does not carry the guest-programmed device state: RELOAD-LIVE-REINIT) unless the
    # operator accepts the guest GPU loss explicitly.
    # A backend state hand-over without the suspend-time flush (state_handover=1,
    # handover_flush=0) additionally needs --allow-unflushed for a transparent reload.
    # D-L165-RECOVERY-FLAG: a reload of a device whose backend reports device_available=0 (a failed
    # reload left it unavailable) is admitted as a recovery without --allow-guest-gpu-loss (its guest
    # GPU state is already lost), so the rollback below, with the failed reload's own flags, is admitted
    # too; qdev-host's reply then says "(recovery)".
    flags = ((" --reset" if reset else "") + (" --allow-guest-gpu-loss" if allow_guest_gpu_loss else "")
             + (" --allow-unflushed" if allow_unflushed else ""))
    arg = f"reload {path}" + flags
    try:
        reply = control_cmd(control_path, arg, timeout=60.0)
    except QdevNoReplyError as e:
        # sent, and no reply: it may have run, so roll back (a failure before connecting raises: nothing was sent)
        reply = f"no reply to the reload ({e})"
    if reply.startswith(_RELOAD_NO_CHANGE):
        # refused before the plugin's reload was called: nothing changed, nothing to roll back (a rollback here
        # would race another reload, or reload the unchanged library)
        raise QdevError(f"device-reload: {reply} (nothing changed: no rollback)")
    if reply.startswith("err reload: ") and _previous_library_serves(control_path, rep0, prev_path, ident0):
        # r4 (PIN-0): the plugin's reload ran and did not succeed, and its report shows the device unchanged (the same
        # process, available, the previous library, no switch counted); otherwise the rollback below
        # (device_available=0: qdev-host admits it as a recovery)
        raise QdevError(f"device-reload: {reply} (the previous library {prev_path} still serves, unchanged: "
                        "no rollback)")
    reload_ok = _reload_acked(reply, path)
    if reload_ok:
        out.append(f"backend reloaded in process: {reply[len('ok'):].strip()}")

    def _rollback(reason: str):
        if not (rollback and prev_path):
            raise QdevError(f"device-reload failed ({reason}); no rollback target")
        out.append(f"HEALTH-GATE FAIL ({reason}); auto-rollback -> {prev_path}")
        try:
            rb = control_cmd(control_path, f"reload {prev_path}" + flags,
                             timeout=60.0)
        except QdevError as e:
            raise QdevError(f"device-reload: rollback to {prev_path} FAILED: {e}")
        if not _reload_acked(rb, prev_path):
            raise QdevError(f"device-reload: rollback to {prev_path} FAILED: {rb}")
        out.append(f"rolled back to {prev_path}: {rb[len('ok'):].strip()}")

    if not reload_ok:
        _rollback(reply)
        return out

    # health + ABI gates; a post-reload read that fails in any way is a FAILED health check (r3)
    try:
        envelope_after = device_abi(control_path)
        rep1 = device_backend(control_path)
        errs1 = _report_int(rep1, "qmu_errors")
        gen1 = _report_int(rep1, "handshake_gen") if reset else None
        gpur1 = _report_int(rep1, "gpu_restarts")
    except Exception as e:   # noqa: BLE001 - every exit after the reload was sent goes through the rollback
        _rollback(f"post-reload health check failed: {e}")
        return out
    problems = []
    if envelope_after != envelope_before:
        problems.append(f"envelope changed {envelope_before!r}->{envelope_after!r} (reboot required)")
    if reset and gen1 <= gen0:
        problems.append(f"HandshakeGeneration did not bump ({gen0}->{gen1})")
    if errs1 > errs0:
        problems.append(f"{errs1 - errs0} new QMU [ERROR] line(s)")
    if gpur1 - gpur0 > expect_gpurestart:
        problems.append(f"gpuRestart delta {gpur1 - gpur0} > expected {expect_gpurestart}")
    if problems:
        _rollback("; ".join(problems))
        return out
    out.append(f"HEALTH-GATE PASS: envelope frozen, "
               f"handshake_gen {rep0.get('handshake_gen', '?')}->{rep1.get('handshake_gen', '?')}, "
               f"0 new QMU errors, gpuRestart delta {gpur1 - gpur0} (<= {expect_gpurestart})")
    out.append(f"backend now: {rep1.get('banner', '?')}")
    return out

def gpu_socket(vmid: int, dev_id: str) -> Path:
    return unit_run_dir(vmid, dev_id) / "gpu.sock"

def build_args(vmid: int, dev: dict) -> list[str]:
    if dev_kind(dev) == "vhost-user-gpu":
        opts = vug_options(dev)
        args = [f"--socket-path={gpu_socket(vmid, dev['id'])}", f"--render-node={opts['render']}"]
        return args + (["--virgl"] if opts["virgl"] else [])
    plugin = PLUGIN_DIR / f"{dev['plugin']}.so"
    if not plugin.exists():
        raise QdevError(f"plugin not installed: {plugin}")
    args = ["--plugin", str(plugin), "--socket", str(device_socket(vmid, dev["id"])),
            "--control", str(device_control(vmid, dev["id"])),
            "--dump-dir", str(STATE_DIR), "--vm-name", f"VM{vmid}-{dev['id']}"]
    conf = load_conf(vmid)
    is_source = display_ports(conf) and dev["id"] == (conf.get("display_source") or "gpu0r")
    if is_source:
        check_source_extras(vmid, conf, dev)   # R3: before its env file and its start
    ports, slot_args = display_source_args(vmid, conf) if is_source else ("", [])
    plugin_args = dev.get("args") or ""
    if ports:       # the generated display-ports replaces one set by hand
        plugin_args = ",".join([kv for kv in plugin_args.split(",") if kv and kv.split("=", 1)[0] != "display-ports"]
                               + [ports])
    if plugin_args:
        args += ["--plugin-args", plugin_args]
    if dev.get("display", True):
        args += ["--display-p2p", str(device_display(vmid, dev["id"]))]
    args += slot_args
    if dev.get("kms"):
        args += ["--kms", dev["kms"]]
    qsm = Path(QSM_BUS.format(vmid=vmid))
    if dev.get("display", True) and qsm.exists():
        args += ["--qemu-display", f"unix:path={qsm}", "--qemu-display-dest", "org.qemu", "--qemu-console", "0"]
    for extra in dev.get("extra", []):
        args.append(extra)
    return args

def write_unit_env(vmid: int, dev: dict) -> None:
    UNIT_DIR.mkdir(parents=True, exist_ok=True)
    p = UNIT_DIR / f"{vmid}-{dev['id']}.env"
    lines = ["QDEV_ARGS=" + " ".join(build_args(vmid, dev))]
    if dev_kind(dev) == "vfio-user":
        for k, v in plugin_env(vmid, dev).items():
            lines.append(f'{k}="' + v.replace("\\", "\\\\").replace('"', '\\"') + '"')
    p.write_text("\n".join(lines) + "\n")
    p.chmod(0o640)

def start_process(vmid: int, dev: dict) -> None:
    if is_boot(dev):
        fresh_mapper_bridge(vmid, dev)
    write_unit_env(vmid, dev)
    unit = dev_unit(vmid, dev)
    run(["systemctl", "reset-failed", unit], check=False)
    run(["systemctl", "start", unit])
    sock = gpu_socket(vmid, dev["id"]) if dev_kind(dev) == "vhost-user-gpu" else device_socket(vmid, dev["id"])
    # a boot device may be a GPU whose driver comes up first; it fails at once when its unit does
    for _ in range(BOOT_START_S * 10 if is_boot(dev) else 50):
        if sock.exists():
            return
        time.sleep(0.1)
        if is_boot(dev) and run(["systemctl", "is-active", unit], check=False).stdout.strip() in ("failed", "inactive"):
            break
    raise QdevError(f"{unit} did not create {sock}; see journalctl -u {unit}")

def stop_process(vmid: int, dev_id: str, kind: str = "vfio-user") -> None:
    run(["systemctl", "stop", unit_name(vmid, dev_id, kind)], check=False)
    run(["systemctl", "reset-failed", unit_name(vmid, dev_id, kind)], check=False)

def process_active(vmid: int, dev_id: str, kind: str = "vfio-user") -> bool:
    return run(["systemctl", "is-active", unit_name(vmid, dev_id, kind)], check=False).stdout.strip() == "active"

def stop_stale_processes(vmid: int, conf: dict) -> list[str]:
    """pre-start: every VM start gets new device processes. A device process that is still active while its VM is
    not running is left from the previous run (a stop that did not finish, a restart that skipped post-stop), and
    `systemctl start` on an active unit is a no-op, so stop it first (SIGTERM, SIGKILL after the unit's TimeoutStopSec).
    Persistent devices keep their process by definition."""
    notes = []
    for d in conf["devices"]:
        kind = dev_kind(d)
        if kind == "tb" or d.get("persistent"):
            continue
        if process_active(vmid, d["id"], kind):
            unit = unit_name(vmid, d["id"], kind)
            t0 = time.monotonic()
            stop_process(vmid, d["id"], kind)
            notes.append(f"{d['id']}: stopped the still-active device process {unit} of the previous run "
                         f"({time.monotonic() - t0:.1f} s) before the start")
    return notes

# ------------------------------------------------------- extra host displays
# DISP-PVE-01 (L118 U7). "displays": ["HDMI-A-1", ...] in VMID.json: connector k (1-based) of the display source's
# card shows the guest's display slot k while the VM owns the panel (qdev-panelctl's display-owner). The source device
# ("display_source", default gpu0r: a qdevctl device, or one another tool starts with an env file in UNIT_DIR) gets
# display-ports = 1 + n (uniq-vgpu: the guest reads it once at boot) and --display-slot-p2p RUNDIR (DIR/display<k>.sock
# per slot); each connector gets a qdev-host-disp@VMID-disp<k> unit running qdev-disp, which follows the owner and the
# connector's hotplug, takes a DRM lease of the connector from the source's control socket and scans slot k out on it.
# "display_kms_copy": true gives qdev-disp --kms-copy (the copy path only).
DISPLAY_MAX = 15                                   # qdev-disp --slot 1..15; uniq-vgpu display-ports 1..16
CONNECTOR_RE = re.compile(r"^[A-Za-z0-9-]{1,32}$")
CARD_RE = re.compile(r"^card[0-9]+$")

def display_source(conf: dict) -> str:
    src = conf.get("display_source") or "gpu0r"
    if not ID_RE.match(src):
        raise QdevError(f"display_source {src!r} is not a device id")
    return src

def display_ports(conf: dict) -> int:
    """The source's display-ports: 1 + the number of extra displays (0: the setting is absent, nothing generated)."""
    n = len(conf.get("displays") or [])
    return 1 + n if n else 0

def display_source_args(vmid: int, conf: dict) -> tuple[str, list[str]]:
    """What the display source's start adds: the plugin arg and the qdev-host options (("", []) without displays)."""
    ports = display_ports(conf)
    if not ports:
        return "", []
    return f"display-ports={ports}", ["--display-slot-p2p", str(unit_run_dir(vmid, display_source(conf)))]

def disp_id(k: int) -> str:
    return f"disp{k}"

# R3 (QMAC 20261207T212332Z item 2): a display sink's env file has its own namespace, UNIT_DIR/disp/VMID-disp<k>.env
# (qdev-host-disp@.service reads /etc/qdev-host/units/disp/%i.env); a device's is UNIT_DIR/VMID-ID.env and a device
# id has no '/', so a device or an externally started source named disp<k> never shares a file with a display sink.
DISP_UNIT_SUBDIR = "disp"

def disp_env_path(vmid: int, k: int) -> Path:
    return UNIT_DIR / DISP_UNIT_SUBDIR / f"{vmid}-{disp_id(k)}.env"

# R3 (QMAC 20261207T212332Z item 3): the qdev-host options a display source's generated args own.  qdev-host parses
# with getopt_long, last value wins: an extra that sets one of these would replace what the display wiring generated
# (display-ports, the slot exports, the card the sinks lease from, the control socket they lease through).
SOURCE_OWNED_LONG = ("plugin-args", "kms", "control", "display-slot-p2p")
# qdev-host.c main(): getopt_long(argc, argv, "p:s:a:P:B:N:V:D:f:K:Q:S:vh", lopts) (name: takes a value), plus
# --display-slot-p2p (qdev-host U6b-1, DISP-SLOT-EXPORT-01).
QDEV_HOST_LONG = {
    "plugin": 1, "socket": 1, "plugin-args": 1, "display-p2p": 1, "display-bus": 1, "display-name": 1, "vm-name": 1,
    "dump-dir": 1, "fps": 1, "verbose": 0, "kms": 1, "on-connect": 1, "on-disconnect": 1, "qemu-display": 1,
    "qemu-display-dest": 1, "qemu-console": 1, "stats-interval": 1, "idle-fps": 1, "idle-after": 1, "head-origin": 1,
    "desktop": 1, "kms-copy": 0, "control": 1, "qemu-qmp": 1, "vm-qmp": 1, "kms-standby": 0, "panel-id": 1, "help": 0,
    "display-slot-p2p": 1}
QDEV_HOST_SHORT = {"p": "plugin", "s": "socket", "a": "plugin-args", "P": "display-p2p", "B": "display-bus",
                   "N": "display-name", "V": "vm-name", "D": "dump-dir", "f": "fps", "K": "kms", "Q": "qemu-display",
                   "S": "stats-interval", "v": "verbose", "h": "help"}

def qdev_host_options(argv: list[str]) -> list[tuple[str | None, str | None, str, list[str]]]:
    """argv as qdev-host's getopt_long reads it: (option, value, token, candidates) per option; option None for an
    unknown or ambiguous one (candidates: the long options it abbreviates).  Exact names win, a unique prefix is an
    abbreviation, --NAME=V or the next token is a value, short options cluster; "--" ends the options."""
    out, i = [], 0
    while i < len(argv):
        t = argv[i]
        if t == "--":
            break
        if t.startswith("--"):
            name, eq, val = t[2:].partition("=")
            cands = [name] if name in QDEV_HOST_LONG else [o for o in QDEV_HOST_LONG if name and o.startswith(name)]
            if len(cands) != 1:
                out.append((None, None, t, cands)); i += 1; continue
            o = cands[0]
            if QDEV_HOST_LONG[o] and not eq:
                val = argv[i + 1] if i + 1 < len(argv) else None
                i += 1
            out.append((o, val if QDEV_HOST_LONG[o] else None, t, cands)); i += 1; continue
        if t.startswith("-") and len(t) > 1:
            for j, ch in enumerate(t[1:], 1):
                o = QDEV_HOST_SHORT.get(ch)
                if o is None:
                    out.append((None, None, t, [])); break
                if QDEV_HOST_LONG[o]:
                    if j + 1 < len(t):
                        val = t[j + 1:]
                    else:
                        val = argv[i + 1] if i + 1 < len(argv) else None
                        i += 1
                    out.append((o, val, t, [o])); break
                out.append((o, None, t, [o]))
        i += 1                                  # an option token, or a non-option argument
    return out

def owned_option_tokens(argv: list[str]) -> list[str]:
    """The tokens of argv that set (or abbreviate ambiguously into) an option the display wiring generates."""
    return [t for o, _, t, cands in qdev_host_options(argv)
            if o in SOURCE_OWNED_LONG or (o is None and any(c in SOURCE_OWNED_LONG for c in cands))]

def check_source_extras(vmid: int, conf: dict, dev: dict | None = None) -> None:
    """Refuse a display source device whose --extra options set what the display wiring generates (DEV: a device
    record not saved yet, checked when it is the source; default: the saved source device)."""
    if not display_ports(conf):
        return
    src = display_source(conf)
    if dev is None:
        dev = find_device(conf, src)
    elif dev.get("id") != src:
        return
    hits = []
    if dev is not None:
        # write_unit_env serializes all extras into QDEV_ARGS, which the service expands into argv words.
        # Parse that joined form rather than assuming each --extra value is already exactly one word.
        try:
            extra_argv = shlex.split(" ".join(dev.get("extra") or []))
        except ValueError as e:
            raise QdevError(f"VM {vmid}: {dev['id']} display source extra options have invalid quoting: {e}") from e
        hits = owned_option_tokens(extra_argv)
    if hits:
        raise QdevError(f"VM {vmid}: {dev['id']} is the display source, and its extra option(s) {' '.join(hits)} would "
                        f"replace the generated {', '.join('--' + o for o in SOURCE_OWNED_LONG)} (qdev-host takes the "
                        "last value); remove the conflicting extras or clear the displays")

# Options of the device process that the dialog has a field for.  They only tune it, so every user of the node service
# may set them; the others (--plugin, --on-connect, sockets...) stay in the free-form text, which is root@pam's.
HOST_OPTIONS = [
    {"name": "fps", "label": "Frame rate", "type": "int", "min": 1, "max": 240,
     "hint": "damage polls per second while the picture changes (default 30)"},
    {"name": "idle-fps", "label": "Idle frame rate", "type": "int", "min": 0, "max": 240,
     "hint": "polls per second without changes (default 10; 0: off)"},
    {"name": "idle-after", "label": "Idle after (s)", "type": "int", "min": 0, "max": 86400,
     "hint": "seconds without changes before the idle rate (default 2)"},
    {"name": "kms-copy", "label": "KMS: always copy", "type": "bool", "hint": "no zero-copy scanout"},
    {"name": "kms-standby", "label": "KMS: standby", "type": "bool",
     "hint": "open the KMS output without taking the monitor"},
    {"name": "panel-id", "label": "KMS: owner ID", "type": "string", "pattern": "[0-9A-Za-z_.-]{1,31}",
     "hint": "this device's name in display-owner (default: the VM ID)"},
    {"name": "head-origin", "label": "Position on the desktop", "type": "string", "pattern": "auto|-?[0-9]{1,5},-?[0-9]{1,5}",
     "hint": "X,Y or auto (default: right of the VM console)"},
    {"name": "desktop", "label": "Desktop size", "type": "string", "pattern": "auto|[0-9]{1,5}x[0-9]{1,5}",
     "hint": "WxH or auto, for pointer mapping"},
    {"name": "stats-interval", "label": "Log statistics every (s)", "type": "int", "min": 0, "max": 86400,
     "hint": "default 0: never"},
    {"name": "verbose", "label": "Verbose log", "type": "bool"},
]
EXTRA_WORD_RE = re.compile(r"^[A-Za-z0-9_=,./:+@%-]+$")

def split_extra(extra: list[str] | None) -> tuple[list[str], dict[str, str]]:
    """A device's extra options as (the free-form words, {HOST_OPTIONS name: value}); options with quoting stay
    free-form, as they are."""
    text = " ".join(extra or [])
    if re.search(r"[\"'\\\\]", text):
        return list(extra or []), {}
    known = {o["name"] for o in HOST_OPTIONS}
    argv, rest, opts, i = text.split(), [], {}, 0
    while i < len(argv):
        t = argv[i]
        if t == "--":
            rest += argv[i:]
            break
        name, eq, val = None, "", ""
        if t.startswith("--"):
            word, eq, val = t[2:].partition("=")
            cands = [word] if word in QDEV_HOST_LONG else [o for o in QDEV_HOST_LONG if word and o.startswith(word)]
            name = cands[0] if len(cands) == 1 else None
        elif len(t) == 2 and t[0] == "-":
            name = QDEV_HOST_SHORT.get(t[1])
        n = 2 if name and QDEV_HOST_LONG[name] and not eq else 1
        if name in known and i + n <= len(argv):
            opts[name] = (val if eq else argv[i + 1]) if QDEV_HOST_LONG[name] else "1"
        else:
            rest += argv[i:i + n]
        i += n
    return rest, opts

def join_extra(old: list[str] | None, text: str | None, options: dict | None) -> list[str]:
    """The extra options after an edit: TEXT replaces the free-form words, OPTIONS the HOST_OPTIONS (None keeps)."""
    rest, opts = split_extra(old)
    new_rest = rest if text is None or text.split() == " ".join(rest).split() else text.split()
    new_opts = opts
    if options is not None:
        if not isinstance(options, dict):
            raise QdevError("options: must be an object")
        new_opts = {}
        specs = {o["name"]: o for o in HOST_OPTIONS}
        for name, value in options.items():
            spec = specs.get(name)
            if not spec:
                raise QdevError(f"unknown qdev-host option {name}")
            if value is None or value == "" or value is False:
                continue
            if spec["type"] == "bool":
                if str(value) not in ("0", "False"):
                    new_opts[name] = "1"
                continue
            value = str(value)
            if spec["type"] == "int":
                if not re.fullmatch(r"[0-9]{1,6}", value) or not spec["min"] <= int(value) <= spec["max"]:
                    raise QdevError(f"{spec['label']} (--{name}) takes {spec['min']}..{spec['max']}")
            elif not re.fullmatch(spec["pattern"], value):
                raise QdevError(f"{spec['label']} (--{name}): {value!r} is not valid ({spec['hint']})")
            new_opts[name] = value
    if new_rest == rest and new_opts == opts:
        return list(old or [])
    if new_rest != rest:
        for word in new_rest:
            if not EXTRA_WORD_RE.match(word):
                raise QdevError(f"extra options: {word!r} has characters the unit's command line cannot carry")
        bad = [t for o, _, t, _ in qdev_host_options(new_rest) if o is None]
        if bad:
            raise QdevError(f"extra options: qdev-host has no option {' '.join(bad)}")
    out = list(new_rest)
    for o in HOST_OPTIONS:
        if o["name"] in new_opts:
            # one word, so that a value such as -10,0 is not read as an option
            out.append(f"--{o['name']}" + (f"={new_opts[o['name']]}" if QDEV_HOST_LONG[o["name"]] else ""))
    return out

def kms_option(argv: list[str]) -> str | None:
    """The --kms value qdev-host takes from argv (--kms V, --kms=V, -K V, -KV): the last one wins."""
    vals = [v for o, v, _, _ in qdev_host_options(argv) if o == "kms"]
    return vals[-1] if vals else None

def source_kms(vmid: int, conf: dict) -> str:
    """The display source's --kms CARD:CONNECTOR: its qdevctl device's, else its unit env file's QDEV_ARGS (the
    value qdev-host would take: kms_option)."""
    src = display_source(conf)
    dev = find_device(conf, src)
    if dev is not None:
        kms = dev.get("kms")
    else:
        envf = UNIT_DIR / f"{vmid}-{src}.env"
        if not envf.exists():
            raise QdevError(f"display source {src} is neither a device of VM {vmid} nor has a unit env file {envf}")
        kms = None
        for line in envf.read_text().splitlines():
            if line.startswith("QDEV_ARGS="):
                kms = kms_option(shlex.split(line[len("QDEV_ARGS="):]))
    if not kms or ":" not in kms:
        raise QdevError(f"display source {src} of VM {vmid} has no --kms CARD:CONNECTOR: an extra display is a DRM "
                        "lease from the source's own card")
    return kms

def display_card(vmid: int, conf: dict, connector: str) -> str:
    """cardN of the display source's --kms (a by-path name resolved), on which CONNECTOR must exist."""
    path = source_kms(vmid, conf).rsplit(":", 1)[0]
    card = Path(os.path.realpath(path)).name
    if not CARD_RE.match(card):
        raise QdevError(f"the display source's KMS card {path} is not a DRM card (resolves to {card})")
    if not (DRM_SYSFS / f"{card}-{connector}").exists():
        raise QdevError(f"connector {connector} is not on {card}, the display source {display_source(conf)}'s card "
                        f"(no {DRM_SYSFS / f'{card}-{connector}'})")
    return card

def disp_args(vmid: int, conf: dict, k: int) -> list[str]:
    conns = conf.get("displays") or []
    if not 1 <= k <= len(conns):
        raise QdevError(f"VM {vmid} has no extra display {k} (displays: {', '.join(conns) or 'none'})")
    conn = conns[k - 1]
    if not isinstance(conn, str) or not CONNECTOR_RE.match(conn):
        raise QdevError(f"VM {vmid} display {k}: connector name {conn!r} is not valid")
    src_dir = unit_run_dir(vmid, display_source(conf))
    args = ["--vmid", str(vmid), "--connector", conn, "--card", display_card(vmid, conf, conn), "--slot", str(k),
            "--control", str(device_control(vmid, display_source(conf))),
            "--display-socket", str(src_dir / f"display{k}.sock")]
    return args + (["--kms-copy"] if conf.get("display_kms_copy") else [])

def write_disp_env(vmid: int, conf: dict, k: int) -> None:
    line = "QDEV_ARGS=" + " ".join(disp_args(vmid, conf, k))
    p = disp_env_path(vmid, k)
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(line + "\n")
    p.chmod(0o640)

def start_display(vmid: int, conf: dict, k: int) -> str:
    """post-start: (re)start connector k's display process on a fresh env file."""
    write_disp_env(vmid, conf, k)
    unit = unit_name(vmid, disp_id(k), "display-sink")
    run(["systemctl", "reset-failed", unit], check=False)
    run(["systemctl", "start", unit])
    return (f"{disp_id(k)}: {conf['displays'][k - 1]} follows the display owner as slot {k} of "
            f"{display_source(conf)} ({unit})")

def stop_displays(vmid: int, conf: dict) -> tuple[list[str], list[str]]:
    """Stop every active display unit of the VM, also those of connectors no longer in its config.

    Returns (stopped, failures).  R3 (QMAC 20261207T212332Z item 4): a unit is reported stopped only when its
    `systemctl stop` succeeded; a failed stop, or a failed discovery of the VM's display units (`list-units`: an
    orphaned unit of a connector no longer configured may then still run), is a failure line instead.  Every unit
    found is still tried (each is independent); the caller decides what a failure means for its phase."""
    failures = []
    units = {unit_name(vmid, disp_id(k), "display-sink") for k in range(1, len(conf.get("displays") or []) + 1)}
    units = {u for u in units if run(["systemctl", "is-active", u], check=False).stdout.strip() == "active"}
    r = run(["systemctl", "list-units", "--plain", "--no-legend", f"qdev-host-disp@{vmid}-*"], check=False)
    if r.returncode != 0:
        failures.append(f"could not list VM {vmid}'s display units (systemctl list-units rc={r.returncode}: "
                        f"{(r.stderr or r.stdout).strip() or 'no output'}); a display unit of a connector no longer "
                        "configured may still run")
    else:
        units |= {u for u in r.stdout.split() if u.startswith(f"qdev-host-disp@{vmid}-disp") and u.endswith(".service")}
    stopped = []
    for u in sorted(units):
        s = run(["systemctl", "stop", u], check=False)
        if s.returncode != 0:
            failures.append(f"could not stop display unit {u} (systemctl stop rc={s.returncode}: "
                            f"{(s.stderr or s.stdout).strip() or 'no output'})")
            continue
        run(["systemctl", "reset-failed", u], check=False)
        stopped.append(u)
    return stopped, failures

def describe_displays(vmid: int, conf: dict) -> dict:
    """The extra host displays for the panel: the setting and the connectors the source's card offers."""
    out = {"connectors": list(conf.get("displays") or []), "kms_copy": bool(conf.get("display_kms_copy")),
           "source": conf.get("display_source") or "gpu0r", "available": [], "error": None}
    try:
        path, own = source_kms(vmid, conf).rsplit(":", 1)
        card = Path(os.path.realpath(path)).name
        for p in sorted(DRM_SYSFS.glob(f"{card}-*")):
            conn = p.name[len(card) + 1:]
            if conn == own or conn.startswith("Writeback"):
                continue
            try:
                status = (p / "status").read_text().strip()
            except OSError:
                status = "unknown"
            out["available"].append({"name": conn, "status": status})
    except (QdevError, OSError, ValueError) as e:
        out["error"] = str(e)
    return out

def set_displays(vmid: int, connectors: list[str] | None, kms_copy: bool | None = None,
                 source: str | None = None) -> list[str]:
    """`qdevctl displays VMID CONNECTOR...` ([] clears; None keeps the list and changes only kms_copy or source)."""
    conf = load_conf(vmid)
    if source is not None:
        if source and not ID_RE.match(source):
            raise QdevError(f"display source {source!r} is not a device id")
        if source and source != "gpu0r":
            conf["display_source"] = source
        else:
            conf.pop("display_source", None)
    if connectors is not None:
        for c in connectors:
            if not CONNECTOR_RE.match(c):
                raise QdevError(f"connector name {c!r}: 1-32 letters, digits or '-' (as in /sys/class/drm/cardN-NAME)")
        if len(set(connectors)) != len(connectors):
            raise QdevError("a connector is listed twice")
        if len(connectors) > DISPLAY_MAX:
            raise QdevError(f"at most {DISPLAY_MAX} extra displays (display-ports 1..{DISPLAY_MAX + 1})")
        if connectors:
            conf["displays"] = list(connectors)
        else:
            conf.pop("displays", None)
    if kms_copy is True:
        conf["display_kms_copy"] = True
    elif kms_copy is False:
        conf.pop("display_kms_copy", None)
    if conf.get("displays"):
        # R3 (QMAC 20261207T212332Z items 1, 3): every check that can fail comes before the first change (the hook
        # copy, a `qm set hookscript`, the saved setting): the source's extras, and check_editable (`qm set` would
        # drop a setting this node's qemu-server cannot read)
        check_source_extras(vmid, conf)
        check_editable(vmid)
        ensure_hookscript(vmid, read_vm_config(vmid), conf)
    save_conf(conf)
    out = []
    ports, opts = display_source_args(vmid, conf)
    src = display_source(conf)
    if not ports:
        out.append(f"VM {vmid}: no extra displays (display units stop with the VM; {src} without display-ports from "
                   "its next start)")
        return out
    out.append(f"VM {vmid}: extra displays {', '.join(conf['displays'])} as slots 1..{len(conf['displays'])} of {src}; "
               "effective at the next VM start (the guest reads its display port count once at boot)")
    if find_device(conf, src) is None:
        out.append(f"{src} is not a qdevctl device: the tool that starts it must add {ports} to its --plugin-args "
                   f"and {' '.join(opts)} to its options (qdevctl display-args {vmid})")
    return out

# ----------------------------------------------------------- reboot policy
# `cold`: an in-guest reboot (or QMP system_reset) becomes a VM-level cold restart. QEMU runs with -action
# reboot=shutdown (stock, QEMU >= 6.0), so a reset request is a SHUTDOWN with reason guest-reset /
# host-qmp-system-reset; PVE's -no-shutdown pauses the VM and qmeventd quits QEMU; the relay unit
# (qdev_reboot_relay.py) reads the reason on its own QMP socket and creates PVE's reboot request, so `qm cleanup`
# starts the VM again: new QEMU, new device processes, new GPU context. `reset` (default): QEMU's in-process reset.
REBOOT_POLICIES = ("cold", "reset")

def relay_socket(vmid: int) -> Path:
    return RUN_DIR / f"reboot-relay-{vmid}.qmp"

def relay_unit(vmid: int) -> str:
    return f"qdev-host-reboot-relay@{vmid}.service"

def reboot_policy_groups(vmid: int) -> str:
    return f"-action reboot=shutdown -qmp unix:{relay_socket(vmid)},server=on,wait=off"

def reboot_policy_patterns(vmid: int) -> list[str]:
    return [r"-action\s+reboot=shutdown", rf"-qmp\s+unix:{re.escape(str(relay_socket(vmid)))},\S*"]

def apply_reboot_policy_args(args: str, vmid: int, policy: str) -> str:
    """The VM's args with the cold-policy groups present exactly once (cold) or absent (reset); everything else as it
    was. Idempotent."""
    if policy not in REBOOT_POLICIES:
        raise QdevError(f"reboot policy must be one of {', '.join(REBOOT_POLICIES)}")
    for pattern in reboot_policy_patterns(vmid):
        args = _drop(args or "", pattern)
    if policy == "cold":
        args = (args + " " + reboot_policy_groups(vmid)).strip()
    return args

def args_reboot_policy(args: str, vmid: int) -> str:
    return "cold" if all(_find(args or "", p) for p in reboot_policy_patterns(vmid)) else "reset"

def live_reboot_policy(vmid: int) -> str | None:
    """The policy the RUNNING QEMU was started with (None when the VM does not run)."""
    try:
        pid = int(Path(f"/var/run/qemu-server/{vmid}.pid").read_text().strip())
        cmd = Path(f"/proc/{pid}/cmdline").read_bytes().split(b"\0")
    except (OSError, ValueError):
        return None
    if not vm_running(vmid):
        return None
    sock = str(relay_socket(vmid)).encode()
    cold = any(a.startswith(b"reboot=shutdown") for a in cmd) and any(a.startswith(b"unix:" + sock + b",") for a in cmd)
    return "cold" if cold else "reset"

def ensure_relay(vmid: int) -> None:
    """The relay's socket directory exists and its unit runs (pre-start of a cold-policy VM; idempotent)."""
    RUN_DIR.mkdir(parents=True, exist_ok=True)
    run(["systemctl", "start", relay_unit(vmid)], check=False)

def set_reboot_policy(vmid: int, policy: str) -> list[str]:
    """Write the policy into the VM's args (a pending change while it runs: effective at its next start), record it
    in /etc/qdev-host/vms/VMID.json and enable (cold) or disable (reset) the relay unit."""
    if policy not in REBOOT_POLICIES:
        raise QdevError(f"reboot policy must be one of {', '.join(REBOOT_POLICIES)}")
    node = vm_node(vmid)
    if node and node != local_node():
        raise QdevError(f"VM {vmid} is on node {node}; run qdevctl there")
    check_editable(vmid)
    cfg = vm_config(vmid)
    conf = load_conf(vmid)
    notes = []
    old = cfg.get("args", "")
    new = apply_reboot_policy_args(old, vmid, policy)
    if new != old:
        qm_set(vmid, "args", new or None)
        notes.append(f"VM {vmid} args: " + ("-action reboot=shutdown + relay QMP socket "
                                            f"{relay_socket(vmid)} added" if policy == "cold" else
                                            "-action reboot=shutdown + relay QMP socket removed"))
    else:
        notes.append(f"VM {vmid} args already carry reboot policy {policy}")
    if policy == "cold":
        if not cfg.get("hookscript"):
            # qdev-host's pre-start keeps the relay socket directory and the relay unit in place before QEMU starts
            ensure_hookscript(vmid, cfg, conf)
        elif not cfg["hookscript"].endswith("/" + HOOK_NAME):
            # a VM's own hookscript stays as it is (taking it over would also start qdev-host's TB/attach hooks);
            # the relay unit, enabled at boot before pve-guests, keeps the socket directory, and its fallback stops
            # device units a cleanup left active
            notes.append(f"VM {vmid} hookscript {cfg['hookscript']} kept (not qdev-host's)")
    conf["reboot_policy"] = policy
    save_conf(conf)
    unit = relay_unit(vmid)
    live = live_reboot_policy(vmid)
    if policy == "cold":
        RUN_DIR.mkdir(parents=True, exist_ok=True)
        run(["systemctl", "enable", "--now", unit])
        notes.append(f"{unit} enabled and running")
    else:
        run(["systemctl", "disable", unit], check=False)
        if live == "cold":
            notes.append(f"{unit} disabled; it keeps serving the running VM (started with the cold policy) and exits "
                         "after that QEMU is gone")
        else:
            run(["systemctl", "stop", unit], check=False)
            notes.append(f"{unit} disabled and stopped")
    if live is None:
        notes.append(f"reboot policy {policy}: effective at the next VM start (VM not running)")
    elif live == policy:
        notes.append(f"reboot policy {policy}: in effect (the running VM was started with it)")
    else:
        notes.append(f"reboot policy {policy}: armed, effective at the next VM start "
                     f"(the running VM keeps {live} until it stops)")
    return notes

# ----------------------------------------------------------- powerdown policy
# `keys`: PVE's Shutdown (QMP system_powerdown) reaches a guest without an ACPI power button (arm64 `virt` without
# ACPI: QEMU pulses the PL061 GPIO key, macOS has no driver for it). The VM gets one more QMP socket of its own; the
# relay unit (qdev_power_relay.py) reads QEMU's POWERDOWN event there and presses a key combination in the guest
# through the VM's v-aux keyboard function (default control+option+command+power: macOS quits its apps and shuts
# down). PVE's own QMP socket is never connected to. `none` (default): system_powerdown as QEMU does it.
POWERDOWN_POLICIES = ("keys", "none")
# fullmatch only (a '$' lets a trailing LF through: two FIFO records); every '+' joins two non-empty elements
POWERDOWN_KEYS_RE = re.compile(r"[A-Za-z0-9_:-]+(?:\+[A-Za-z0-9_:-]+)*")
POWERDOWN_KEYS_MAX = 120
POWERDOWN_KEYS_DEFAULT = "control+option+command+power"

def power_relay_socket(vmid: int) -> Path:
    return RUN_DIR / f"power-relay-{vmid}.qmp"

def power_relay_unit(vmid: int) -> str:
    return f"qdev-host-power-relay@{vmid}.service"

def powerdown_policy_groups(vmid: int) -> str:
    return f"-qmp unix:{power_relay_socket(vmid)},server=on,wait=off"

def powerdown_policy_patterns(vmid: int) -> list[str]:
    return [rf"-qmp\s+unix:{re.escape(str(power_relay_socket(vmid)))},\S*"]

def apply_powerdown_policy_args(args: str, vmid: int, policy: str) -> str:
    """The VM's args with the relay's QMP socket present exactly once (keys) or absent (none); everything else as it
    was. Idempotent."""
    if policy not in POWERDOWN_POLICIES:
        raise QdevError(f"powerdown policy must be one of {', '.join(POWERDOWN_POLICIES)}")
    for pattern in powerdown_policy_patterns(vmid):
        args = _drop(args or "", pattern)
    if policy == "keys":
        args = (args + " " + powerdown_policy_groups(vmid)).strip()
    return args

def args_powerdown_policy(args: str, vmid: int) -> str:
    return "keys" if all(_find(args or "", p) for p in powerdown_policy_patterns(vmid)) else "none"

def live_powerdown_policy(vmid: int) -> str | None:
    """The policy the RUNNING QEMU was started with (None when the VM does not run)."""
    try:
        pid = int(Path(f"/var/run/qemu-server/{vmid}.pid").read_text().strip())
        cmd = Path(f"/proc/{pid}/cmdline").read_bytes().split(b"\0")
    except (OSError, ValueError):
        return None
    if not vm_running(vmid):
        return None
    sock = str(power_relay_socket(vmid)).encode()
    return "keys" if any(a.startswith(b"unix:" + sock + b",") for a in cmd) else "none"

def ensure_power_relay(vmid: int) -> None:
    """The relay's socket directory exists and its unit runs (pre-start of a keys-policy VM; idempotent)."""
    RUN_DIR.mkdir(parents=True, exist_ok=True)
    run(["systemctl", "start", power_relay_unit(vmid)], check=False)

def set_powerdown_policy(vmid: int, policy: str, keys: str | None = None, hold_ms: int | None = None) -> list[str]:
    """Write the policy into the VM's args (a pending change while it runs: effective at its next start), record it
    (and the combination) in /etc/qdev-host/vms/VMID.json and enable (keys) or disable (none) the relay unit."""
    if policy not in POWERDOWN_POLICIES:
        raise QdevError(f"powerdown policy must be one of {', '.join(POWERDOWN_POLICIES)}")
    if keys is not None and (len(keys) > POWERDOWN_KEYS_MAX or not POWERDOWN_KEYS_RE.fullmatch(keys)):
        raise QdevError("--keys takes one key combination of v-aux's key table (letters, digits, _ : + -), "
                        "e.g. control+option+command+power")
    if hold_ms is not None and not 0 <= hold_ms <= 10000:
        raise QdevError("--hold-ms takes 0..10000")
    node = vm_node(vmid)
    if node and node != local_node():
        raise QdevError(f"VM {vmid} is on node {node}; run qdevctl there")
    check_editable(vmid)
    cfg = vm_config(vmid)
    conf = load_conf(vmid)
    notes = []
    old = cfg.get("args", "")
    new = apply_powerdown_policy_args(old, vmid, policy)
    if new != old:
        qm_set(vmid, "args", new or None)
        notes.append(f"VM {vmid} args: relay QMP socket {power_relay_socket(vmid)} "
                     + ("added" if policy == "keys" else "removed"))
    else:
        notes.append(f"VM {vmid} args already carry powerdown policy {policy}")
    if policy == "keys" and cfg.get("hookscript") and not cfg["hookscript"].endswith("/" + HOOK_NAME):
        # a VM's own hookscript stays as it is; the relay unit, enabled at boot before pve-guests, keeps the socket
        # directory
        notes.append(f"VM {vmid} hookscript {cfg['hookscript']} kept (not qdev-host's)")
    elif policy == "keys" and not cfg.get("hookscript"):
        ensure_hookscript(vmid, cfg, conf)
    conf["powerdown_policy"] = policy
    if keys is not None:
        conf["powerdown_keys"] = keys
    if hold_ms is not None:
        conf["powerdown_hold_ms"] = hold_ms
    save_conf(conf)
    if policy == "keys":
        notes.append(f"POWERDOWN presses {conf.get('powerdown_keys') or 'control+option+command+power'} for "
                     f"{conf.get('powerdown_hold_ms', 200)} ms through /run/v-aux/keyboard-{vmid}.ctl "
                     "(the VM's v-aux keyboard function)")
    unit = power_relay_unit(vmid)
    live = live_powerdown_policy(vmid)
    if policy == "keys":
        RUN_DIR.mkdir(parents=True, exist_ok=True)
        run(["systemctl", "enable", "--now", unit])
        notes.append(f"{unit} enabled and running")
    else:
        run(["systemctl", "disable", unit], check=False)
        if live == "keys":
            notes.append(f"{unit} disabled; the running VM was started with its socket: it presses nothing any more "
                         "and exits after that QEMU is gone")
        else:
            run(["systemctl", "stop", unit], check=False)
            notes.append(f"{unit} disabled and stopped")
    if live is None:
        notes.append(f"powerdown policy {policy}: effective at the next VM start (VM not running)")
    elif live == policy:
        notes.append(f"powerdown policy {policy}: in effect (the running VM was started with it)")
    else:
        notes.append(f"powerdown policy {policy}: armed, effective at the next VM start "
                     f"(the running VM keeps {live} until it stops)")
    return notes

# --------------------------------------------------------------- flows
def attach(vmid: int, dev: dict) -> str:
    """Start the device process (if needed) and hot-plug it. Returns a status line."""
    if dev_kind(dev) == "tb":
        import qdev_tb
        if not vm_running(vmid):
            return f"{dev['id']}: present from the next VM start"
        return qdev_tb.plug(vmid, load_conf(vmid), dev)
    if dev_kind(dev) == "vhost-user-gpu":
        # on the QEMU command line from the VM start: QEMU's D-Bus display exports only
        # the consoles that exist when it starts, so this GPU is never hot-plugged
        if vm_running(vmid) and device_present(vmid, dev["id"]):
            return f"{dev['id']}: attached"
        return f"{dev['id']}: present from the next VM start"
    if is_boot(dev):
        # on the QEMU command line, at its own slot: never hot-plugged
        if vm_running(vmid) and device_present(vmid, dev["id"]):
            return f"{dev['id']}: attached"
        return f"{dev['id']}: present from the next VM start"
    if not process_active(vmid, dev["id"]):
        start_process(vmid, dev)
    if device_present(vmid, dev["id"]):
        return f"{dev['id']}: already attached"
    if not bus_present(vmid, dev["bus"]):
        return (f"{dev['id']}: bus {dev['bus']} is not in the running VM "
                f"(the root port is added at the next VM start); process running, not attached")
    if dev["bus"].startswith("qdev-tb"):
        import qdev_tb
        qdev_tb.power_slot(vmid, load_conf(vmid), vm_config(vmid), dev["bus"])
    device_add(vmid, dev, device_socket(vmid, dev["id"]))
    return f"{dev['id']}: attached to {dev['bus']} (plugin {dev['plugin']})"

def detach(vmid: int, dev: dict, keep_process: bool) -> str:
    if dev_kind(dev) == "tb":
        import qdev_tb
        return qdev_tb.unplug(vmid, dev) if vm_running(vmid) else f"{dev['id']}: VM not running"
    if dev_kind(dev) == "vhost-user-gpu":
        if vm_running(vmid):
            return f"{dev['id']}: stays in the running VM until it stops"
        stop_process(vmid, dev["id"], "vhost-user-gpu")
        return f"{dev['id']}: process stopped"
    if is_boot(dev):
        if vm_running(vmid):
            return f"{dev['id']}: stays in the running VM until it stops"
        stop_process(vmid, dev["id"])
        return f"{dev['id']}: process stopped"
    gone = True
    if vm_running(vmid):
        gone = device_del(vmid, dev["id"])
    if not gone:
        # the guest still has the device: its process stays until the VM stops (post-stop)
        return (f"{dev['id']}: device_del sent, the guest has not released it yet; its process runs until "
                "the device is gone or the VM stops")
    if not keep_process:
        stop_process(vmid, dev["id"])
    return f"{dev['id']}: detached" + ("" if keep_process else ", process stopped")

# ------------------------------------------------------------ validation
ID_RE = re.compile(r"^[A-Za-z][A-Za-z0-9_-]{0,31}$")
# plugin args are a comma separated k=v list; keep them free of shell/quote characters
ARGS_RE = re.compile(r"^[A-Za-z0-9_=,./:+@-]*$")
KMS_RE = re.compile(r"^/dev/dri/card[0-9]+:[A-Za-z0-9-]+$")
BUS_RE = re.compile(r"^[A-Za-z0-9_.-]{1,32}$")
ADDR_RE = re.compile(r"^0x[0-9a-fA-F]{1,2}$")

def validate_device(dev_id: str, plugin: str, args: str, bus: str, kms: str | None) -> None:
    if not ID_RE.match(dev_id or ""):
        raise QdevError("device id must be 1-32 characters: letters, digits, '-' or '_' (starting with a letter)")
    if not plugin_available(plugin):
        where = VUG_BINARY if plugin in BUILTIN_PLUGINS else PLUGIN_DIR / (plugin + ".so")
        raise QdevError(f"plugin not installed: {plugin} (looked for {where})")
    # PVE's netN syntax of a TB network device starts with a bare model ("virtio,bridge=vmbr0")
    bare_ok = plugin_kind(plugin) == "tb"
    if args and (not ARGS_RE.match(args) or
                 (any(not kv.split("=", 1)[0] for kv in args.split(",")) if bare_ok
                  else not args_well_formed(plugin, args))):
        raise QdevError("plugin args must be a comma separated list of key=value pairs")
    if not BUS_RE.match(bus or ""):
        raise QdevError("invalid bus id")
    if kms:
        if not KMS_RE.match(kms):
            raise QdevError("KMS output must look like /dev/dri/cardN:CONNECTOR")
        card, conn = kms.split(":", 1)
        if not Path(card).exists() or not Path(f"/sys/class/drm/{Path(card).name}-{conn}").exists():
            raise QdevError(f"KMS output {kms} does not exist on this node")
    if plugin_kind(plugin) == "vhost-user-gpu":
        if kms:
            raise QdevError(f"{plugin} has no KMS output: QEMU's display shows it")
        vug_options({"plugin": plugin, "args": args})

def guest_arch(cfg: dict[str, str]) -> str:
    """The VM's architecture: its "arch" option, else the node's own (PVE's default)."""
    arch = cfg.get("arch", "")
    if arch:
        return arch
    return "aarch64" if os.uname().machine in ("aarch64", "arm64") else "x86_64"

def is_q35(cfg: dict[str, str]) -> bool:
    first = cfg.get("machine", "").split(",")[0]
    return first == "q35" or first.startswith("pc-q35")

def is_arm_virt(cfg: dict[str, str]) -> bool:
    """An aarch64 VM on QEMU's virt machine (PVE's only arm64 machine, also when unset)."""
    first = cfg.get("machine", "").split(",")[0]
    return guest_arch(cfg) == "aarch64" and (first in ("", "virt") or first.startswith("virt-"))

def is_pcie_machine(cfg: dict[str, str]) -> bool:
    """A machine whose root bus takes PCIe root ports with native hot-plug: q35, arm64 virt."""
    return is_q35(cfg) or is_arm_virt(cfg)

def machine_text(cfg: dict[str, str]) -> str:
    return cfg.get("machine") or ("virt" if guest_arch(cfg) == "aarch64" else "i440fx")

# -------------------------------------------------------------- cluster
def local_node() -> str:
    return socket.gethostname().split(".")[0]

def vm_node(vmid: int) -> str | None:
    """Node that owns VMID according to pmxcfs (None if unknown)."""
    try:
        ids = json.loads(Path("/etc/pve/.vmlist").read_text()).get("ids", {})
    except (OSError, ValueError):
        return None
    ent = ids.get(str(vmid))
    return ent.get("node") if ent else None

# ------------------------------------------------- vhost-user-gpu devices
RENDER_RE = re.compile(r"^/dev/dri/renderD[0-9]+$")

def list_render_nodes() -> list[dict]:
    out = []
    for node in sorted(Path("/dev/dri").glob("renderD*")):
        sysdev = Path("/sys/class/drm") / node.name / "device"
        try:
            driver = Path(os.readlink(sysdev / "driver")).name
        except OSError:
            driver = "?"
        pci = sysdev.resolve().name if sysdev.exists() else ""
        out.append({"path": str(node), "driver": driver, "pci": pci})
    return out

def vug_options(dev: dict) -> dict:
    """Validated settings of a vhost-user-gpu device from its plugin args."""
    a = parse_args(dev.get("args", ""))
    unknown = set(a) - {"render", "display", "vga", "outputs", "xres", "yres", "virgl"}
    if unknown:
        raise QdevError(f"{dev['plugin']}: unknown setting(s) {', '.join(sorted(unknown))}")
    def number(key: str, default: int, low: int, high: int) -> int:
        try:
            v = int(a.get(key) or default)
        except ValueError:
            raise QdevError(f"{key} must be a number") from None
        if not low <= v <= high:
            raise QdevError(f"{key} must be {low}..{high}")
        return v
    def flag(key: str, default: bool) -> bool:
        v = a.get(key, "")
        if v == "":
            return default
        if v not in ("0", "1"):
            raise QdevError(f"{key} must be 0 or 1")
        return v == "1"
    render = a.get("render") or ""
    if not render:
        nodes = list_render_nodes()
        if not nodes:
            raise QdevError("this node has no DRM render node (/dev/dri/renderD*)")
        render = nodes[0]["path"]
    if not RENDER_RE.match(render) or not Path(render).exists():
        raise QdevError(f"render node {render} does not exist on this node")
    display = a.get("display", "")
    if display and "vga" in a:
        raise QdevError("give display=primary|vga|secondary or the older vga=1|0, not both")
    if not display:
        legacy = a.get("vga", "")
        if legacy not in ("", "0", "1"):
            raise QdevError("vga must be 0 or 1")
        display = {"": "primary", "1": "vga", "0": "secondary"}[legacy]
    if display not in ("primary", "vga", "secondary"):
        raise QdevError("display must be primary, vga or secondary")
    return {"render": render, "display": display, "primary": display != "secondary",
            "vga": display == "vga", "virgl": flag("virgl", True),
            "outputs": number("outputs", 1, 1, 4), "xres": number("xres", 1280, 640, 7680),
            "yres": number("yres", 800, 480, 4320)}

def _drop(args: str, pattern: str) -> str:
    """args without the whitespace-free option groups matching PATTERN (an -option plus its value)."""
    return re.sub(r"(?:^|\s+)" + pattern + r"(?=\s|$)", "", args).strip()

def _find(args: str, pattern: str) -> str | None:
    m = re.search(r"(?:^|\s)(" + pattern + r")(?=\s|$)", args)
    return m.group(1) if m else None

def vug_groups(vmid: int, dev: dict) -> str:
    o = vug_options(dev)
    chardev = f"qdev-{dev['id']}"
    driver = "vhost-user-vga" if o["display"] == "vga" else "vhost-user-gpu-pci"
    return (f"-chardev socket,id={chardev},path={gpu_socket(vmid, dev['id'])} "
            f"-device {driver},id={dev['id']},chardev={chardev},bus={dev['bus']},"
            f"max_outputs={o['outputs']},xres={o['xres']},yres={o['yres']}")

def vug_patterns(dev_id: str) -> list[str]:
    i = re.escape(dev_id)
    return [rf"-chardev\s+socket,id=qdev-{i},\S*", rf"-device\s+vhost-user-(?:vga|gpu-pci),id={i},\S*"]

# ------------------------------------------------------------ boot devices
# A vfio-user device with an "addr" sits at that slot of pcie.0 from the VM's start: a GPU whose option ROM draws the
# firmware's screen, a device the guest only takes at boot.  It is on QEMU's command line (args), so its process
# listens before QEMU starts (pre-start) and it is never hot-plugged or unplugged.
BOOT_BUS = "pcie.0"
BOOT_ADDR_RE = re.compile(r"^0x(0?[1-9a-fA-F]|1[0-9a-fA-F])$")
ROM_RE = re.compile(r"^/[A-Za-z0-9_./+@-]+$")
BOOT_START_S = 30

def is_boot(dev: dict) -> bool:
    return bool(dev.get("addr")) and dev_kind(dev) == "vfio-user"

def boot_pattern(dev_id: str) -> str:
    return r"""-device\s+'\{"driver":"vfio-user-pci","id":"%s",[^']*\}'""" % re.escape(dev_id)

def boot_group(vmid: int, dev: dict) -> str:
    opts = {"driver": "vfio-user-pci", "id": dev["id"], "bus": BOOT_BUS, "addr": dev["addr"]}
    if dev.get("msg_timeout"):
        opts["x-msg-timeout"] = int(dev["msg_timeout"])
    opts["socket"] = {"type": "unix", "path": str(device_socket(vmid, dev["id"]))}
    if dev.get("rom"):
        opts["romfile"] = dev["rom"]
    return "-device '" + json.dumps(opts, separators=(",", ":")) + "'"

def boot_slots(args: str) -> dict[int, str]:
    """Slots of pcie.0 the VM's args use, in either -device form: {slot: device id}."""
    out = {}
    for o in re.findall(r"-device\s+('[^']*'|\S+)", args or ""):
        o = o.strip("'")
        if o.startswith("{"):
            try:
                p = json.loads(o)
            except ValueError:
                continue
        else:
            p = dict(x.split("=", 1) for x in o.split(",") if "=" in x)
        if p.get("bus") == BOOT_BUS and p.get("addr"):
            try:
                out[int(str(p["addr"]).split(".")[0], 16)] = str(p.get("id") or "a device of the VM's args")
            except ValueError:
                pass
    return out

def check_boot(vmid: int, conf: dict, cfg: dict[str, str], dev: dict) -> None:
    """Refuses what would keep the VM from starting: a taken slot, a missing option ROM."""
    import qdev_tb
    if dev_kind(dev) != "vfio-user":
        raise QdevError(f"{dev['plugin']} takes no slot of its own (--addr)")
    if dev["bus"] != BOOT_BUS:
        raise QdevError(f"a device with a slot of its own (--addr) is on {BOOT_BUS}, not on {dev['bus']}")
    if not BOOT_ADDR_RE.match(dev["addr"]):
        raise QdevError("the slot must be 0x1 to 0x1f, e.g. 0x5")
    slot = int(dev["addr"], 16)
    if slot == qdev_tb.TB_SLOT:
        raise QdevError(f"slot {dev['addr']} is the TB bus's (its ports are 09.0 to 09.7): take another one, e.g. 0x7")
    used = {s: i for s, i in boot_slots(cfg.get("args", "")).items() if i != dev["id"]}
    used.update({int(d["addr"], 16): d["id"] for d in conf["devices"] if is_boot(d) and d["id"] != dev["id"]})
    if slot in used:
        raise QdevError(f"slot {dev['addr']} of {BOOT_BUS} already holds {used[slot]}: take another one")
    if dev.get("rom"):
        if not ROM_RE.match(dev["rom"]):
            raise QdevError("the option ROM must be an absolute path without spaces")
        if not Path(dev["rom"]).is_file():
            raise QdevError(f"no option ROM file {dev['rom']}")
    if dev.get("msg_timeout") is not None and not 1 <= int(dev["msg_timeout"]) <= 3600000:
        raise QdevError("the message timeout is 1 to 3600000 ms")

def fresh_mapper_bridge(vmid: int, dev: dict) -> None:
    """The GPU and the video device of a VM meet in a shared memory object that the GPU makes, or goes on with when
    an earlier process left one.  A new VM start needs a new one: removed before the GPU starts, when the name is this
    VM's own (/uniqvgpu-VMID-mapper); one name for the whole node may be another VM's."""
    name = plugin_env(vmid, dev).get("PVG_MAPPER_BRIDGE_SHM", "")
    if dev["plugin"] == "uniq-vgpu" and re.match(rf"^/[A-Za-z_-]+-{vmid}(-[A-Za-z_-]+)?$", name):
        (SHM_DIR / name[1:]).unlink(missing_ok=True)

# The VM's RAM as a shared memfd: the object is in MEM_DIR/VMID.cfg (-readconfig), written again from the VM's
# memory at every start, so a changed memory size needs nothing else.  Before 0.6.8 the object, with its size,
# was in args (SHARED_MEM_OBJECT); such args are still recognised and rewritten.
MEM_DIR = STATE_DIR / "mem"
SHARED_MEM_OBJECT = rf"-object\s+memory-backend-memfd,id={SHARED_MEM_ID},\S*"
SHARED_MEM_CFG = r"-readconfig\s+/var/lib/qdev-host/mem/[0-9]+\.cfg"
SHARED_MEM_PATTERNS = [SHARED_MEM_OBJECT, SHARED_MEM_CFG, rf"-machine\s+memory-backend={SHARED_MEM_ID}"]

def mem_cfg_path(vmid: int) -> Path:
    return MEM_DIR / f"{vmid}.cfg"

def has_qdev_mem(args: str) -> bool:
    """qdev-host's shared memory backend is in these args (either form)."""
    return bool(_find(args or "", SHARED_MEM_OBJECT) or _find(args or "", SHARED_MEM_CFG))

def write_mem_cfg(vmid: int, cfg: dict[str, str]) -> None:
    """The memfd object QEMU reads with -readconfig, sized from the VM's memory."""
    MEM_DIR.mkdir(parents=True, exist_ok=True)
    text = (f'[object "{SHARED_MEM_ID}"]\n  qom-type = "memory-backend-memfd"\n'
            f'  size = "{vm_memory(cfg)}M"\n  share = "on"\n')
    path = mem_cfg_path(vmid)
    tmp = path.with_suffix(".tmp")
    tmp.write_text(text)
    tmp.replace(path)
QSM_GPU_PATTERN = rf"-device\s+virtio-vga-gl,id={QSM_GPU_ID}\S*"

def vm_memory(cfg: dict[str, str]) -> int:
    value = cfg.get("memory", "")
    m = re.match(r"^(?:current=)?([0-9]+)", value)
    if not m:
        raise QdevError("set the VM's memory explicitly: the shared memory backend needs its size")
    return int(m.group(1))

def args_share_memory(args: str) -> bool:
    """The VM's args already back its RAM with a shared memory backend of their own (not qdev-host's)."""
    for m in re.finditer(r"-machine\s+(?:\S*,)?memory-backend=([^,\s]+)", args or ""):
        bid = m.group(1)
        if bid == SHARED_MEM_ID:
            continue
        for o in re.finditer(r"-object\s+memory-backend-(?:memfd|file),(\S+)", args or ""):
            opts = dict(x.split("=", 1) for x in o.group(1).split(",") if "=" in x)
            if opts.get("id") == bid and opts.get("share") in ("on", "true", "yes"):
                return True
    return False

def memory_is_shared(cfg: dict[str, str]) -> bool:
    return (bool(cfg.get("hugepages")) or any(re.match(r"^virtiofs\d+$", k) for k in cfg)
            or args_share_memory(cfg.get("args", "")))

def running_memory_shared(vmid: int) -> bool:
    """The running QEMU's RAM is in a shared memory backend (hugepages, virtiofs, a memfd with share=on)."""
    try:
        pid = int(Path(f"/var/run/qemu-server/{vmid}.pid").read_text().strip())
        cmd = Path(f"/proc/{pid}/cmdline").read_bytes().decode(errors="replace").split("\0")
    except (OSError, ValueError):
        return False
    if str(mem_cfg_path(vmid)) in cmd:
        return True     # qdev-host's memfd, share=on, from its -readconfig file
    return any(re.match(r"memory-backend-(?:memfd|file),", a) and re.search(r"(?:^|,)share=(?:on|true|yes)(?:,|$)", a)
               for a in cmd)

def shared_memory_groups(vmid: int, cfg: dict[str, str]) -> str:
    """The args that give the VM shared memory, or '' when PVE already does; writes the memfd's
    -readconfig file."""
    if memory_is_shared(cfg):
        return ""
    if cfg.get("numa") == "1":
        raise QdevError("the VM uses NUMA nodes; give it hugepages or a virtiofs device, which share its memory")
    if "memory" in cfg.get("hotplug", "network,disk,usb").split(","):
        raise QdevError("the VM hot-plugs memory; give it hugepages or a virtiofs device, which share its memory")
    write_mem_cfg(vmid, cfg)
    return f"-readconfig {mem_cfg_path(vmid)} -machine memory-backend={SHARED_MEM_ID}"

def shared_memory_mismatch(cfg: dict[str, str], vmid: int | None = None) -> str | None:
    """A reason the VM would not start with its shared memory args, or None."""
    args = cfg.get("args", "")
    if not has_qdev_mem(args):
        return None
    if vmid is not None and _find(args, SHARED_MEM_CFG) and str(mem_cfg_path(vmid)) not in args:
        return "the VM's args read another VM's shared memory file (a clone?)"
    if memory_is_shared(cfg):
        return "the VM now has hugepages or a virtiofs device, and also qdev-host's memory backend"
    obj = _find(args, SHARED_MEM_OBJECT)
    if not obj:
        try:
            vm_memory(cfg)          # the -readconfig file gets its size at the start
        except QdevError as e:
            return str(e)
        return None
    m = re.search(r"size=([0-9]+)M", obj)
    try:
        want = vm_memory(cfg)
    except QdevError as e:
        return str(e)
    if not m or int(m.group(1)) != want:
        return f"the VM's memory is {want} MiB, qdev-host's shared memory backend {m.group(1) if m else '?'} MiB"
    return None

def apply_vug_args(vmid: int, conf: dict, cfg: dict[str, str], gpu_notes: bool = True) -> list[str]:
    """Rewrite the qdev-host parts of the VM's args (and vga) for its vhost-user-gpu devices.

    Removes every group qdev-host owns, then puts back the current ones after the
    root port, so a re-run gives the same result.  Returns notes for the user; with
    gpu_notes False (another kind of device changed) none about the VM's GPUs."""
    notes = []
    args = cfg.get("args", "")
    had_mem = has_qdev_mem(args)
    for dev in conf["devices"]:
        for pat in vug_patterns(dev["id"]) + [boot_pattern(dev["id"])]:
            args = _drop(args, pat)
    for pat in SHARED_MEM_PATTERNS:
        args = _drop(args, pat)
    vugs = [d for d in conf["devices"] if dev_kind(d) == "vhost-user-gpu"]
    primary = [d for d in vugs if vug_options(d)["primary"]]
    if len(primary) > 1:
        raise QdevError("only one qdev-host GPU can be the primary display")
    # QSM's in-process VirGL GPU gives way to a primary qdev-host GPU and comes back without one
    qsm_gpu = _find(args, QSM_GPU_PATTERN)
    if primary and qsm_gpu:
        conf["replaced_qsm_gpu"] = qsm_gpu
        # remember the option group in front of it, to put it back in the same place
        before = args[:args.find(qsm_gpu)].rstrip()
        cut = before.rfind(" -")
        conf["replaced_qsm_gpu_after"] = before[cut + 1:] if cut >= 0 else before
        args = _drop(args, QSM_GPU_PATTERN)
        notes.append("QSM Direct's in-process VirGL GPU gives way to this GPU while it exists "
                     "(qsm-pve-direct 0.4.0+stock4.14~exp233 or later shows it and keeps it so)")
    elif not primary and conf.get("replaced_qsm_gpu"):
        gpu, after = conf.pop("replaced_qsm_gpu"), conf.pop("replaced_qsm_gpu_after", "")
        if after and after in args:
            args = args.replace(after, f"{after} {gpu}", 1)
        else:
            args = f"{gpu} {args}".strip()
    if vugs or any(needs_shared_memory(d) for d in conf["devices"]):
        mem = shared_memory_groups(vmid, {**cfg, "args": args})
        groups = " ".join(vug_groups(vmid, d) for d in vugs)
        args = " ".join(x for x in (args, mem, groups) if x)
        if mem and not had_mem:
            notes.append(f"the VM's {vm_memory(cfg)} MiB of memory are shared with qdev-host's device processes "
                         "(a memfd backend; its size follows the VM's memory at every start)")
        if not mem:
            mem_cfg_path(vmid).unlink(missing_ok=True)
    else:
        mem_cfg_path(vmid).unlink(missing_ok=True)
    args = " ".join(x for x in (args, *(boot_group(vmid, d) for d in conf["devices"] if is_boot(d))) if x)
    qm_set(vmid, "args", args or None)
    # the VM's own display device would come first, so QSM would not show the GPU
    vga_now = cfg.get("vga")
    if primary and cfg.get("dbus-display") in ("1", "on", "yes", "true"):
        raise QdevError("the VM uses the native shared display of the older QSM preview (dbus-display), which "
                        "needs a graphical Display: switch it to QSM Display1 VirGL in Hardware > Display and its "
                        "sound to QSM Console first, or add this GPU with display=secondary")
    if primary and "saved_vga" not in conf:
        if vga_now != "none":
            conf["saved_vga"] = vga_now
            qm_set(vmid, "vga", "none")
            notes.append(f"Display set to none (was {vga_now or 'default'}); it comes back when the GPU is removed")
    elif not primary and "saved_vga" in conf:
        qm_set(vmid, "vga", conf.pop("saved_vga"))
    if gpu_notes and vugs and not _find(args, r"-display\s+\S*gl=(?:on|core|es)\S*"):
        notes.append("the VM has no OpenGL display (QSM Display1 VirGL): the GPU renders, but its picture is not shown")
    return notes

# ---------------------------------------------------------- inventories
def list_plugins() -> list[dict]:
    """Installed plugins with their optional sidecar metadata (NAME.json next to NAME.so)."""
    out = []
    for so in sorted(PLUGIN_DIR.glob("*.so")):
        meta = {}
        side = so.with_suffix(".json")
        if side.exists():
            try:
                meta = json.loads(side.read_text())
            except ValueError:
                meta = {}
        meta = {**PLUGIN_DEFAULTS.get(so.stem, {}), **(meta if isinstance(meta, dict) else {})}
        out.append({"name": so.stem, "kind": "vfio-user", "title": meta.get("title", so.stem),
                    "description": meta.get("description", ""), "args": plugin_args(so.stem, meta), "list_args": sorted(list_args(so.stem)),
                    "fields": plugin_fields(so.stem), "shared_memory": bool(meta.get("shared_memory"))})
    for name, meta in BUILTIN_PLUGINS.items():  # after the .so plugins: tb-vga stays the dialog's default
        if plugin_available(name):
            entry = {"name": name, "kind": meta["kind"], "title": meta["title"],
                     "description": meta["description"], "args": meta["args"], "fields": meta["fields"]}
            if meta.get("dialog"):
                entry["dialog"] = meta["dialog"]
            out.append(entry)
    return out

def list_kms_outputs() -> list[dict]:
    """DRM connectors of this node as /dev/dri/cardN:CONNECTOR specs with their status."""
    out = []
    for status in sorted(Path("/sys/class/drm").glob("card*-*/status")):
        name = status.parent.name  # card1-HDMI-A-1
        card, conn = name.split("-", 1)
        if conn.startswith("Writeback"):
            continue
        try:
            st = status.read_text().strip()
        except OSError:
            continue
        out.append({"spec": f"/dev/dri/{card}:{conn}", "status": st})
    return out

# ------------------------------------------------------------- operations
def add_device(vmid: int, dev_id: str, plugin: str, args: str = "", bus: str = "", display: bool = True,
               kms: str | None = None, persistent: bool = False, port_addr: str | None = None,
               extra: list[str] | None = None, addr: str | None = None, rom: str | None = None,
               msg_timeout: int | None = None) -> list[str]:
    """Define a device for VMID (and hot-plug it if the VM runs). Returns status lines.

    BUS "" or "tb" puts the device on a free port of the VM's TB bus (from 0.6.0);
    qdev-rp0 (the root port of earlier versions) and PVE's ports stay possible.
    ADDR makes it a boot device: at that slot of pcie.0 from the VM's start (from 0.6.10)."""
    import qdev_tb
    msgs = []
    if (rom or msg_timeout is not None) and not addr:
        raise QdevError("an option ROM and a message timeout are for a device with a slot of its own (--addr)")
    bus = bus or (BOOT_BUS if addr else "tb")
    validate_device(dev_id, plugin, args or "", bus, kms)
    if port_addr and not ADDR_RE.match(port_addr):
        raise QdevError("port address must be like 0x08")
    conf = load_conf(vmid)
    if find_device(conf, dev_id):
        raise QdevError(f"device {dev_id} already defined for VM {vmid}")
    cfg = vm_config(vmid)
    if not is_pcie_machine(cfg):
        raise QdevError(f"VM {vmid} is not a q35 or arm64 virt machine (machine: {machine_text(cfg)}); "
                        "PCIe hot-plug needs one")
    dev = {"id": dev_id, "plugin": plugin, "args": args or "", "bus": bus, "display": bool(display),
           "kms": kms or None, "persistent": bool(persistent), "extra": extra or []}
    check_source_extras(vmid, conf, dev)   # DISP-PVE-01 R3: the VM's display source, before any change
    if plugin_kind(plugin) == "tb":
        if kms:
            raise QdevError(f"{plugin} has no KMS output")
        dev.update(display=False, kms=None, persistent=False, extra=[])
        return qdev_tb.add(vmid, conf, cfg, dev)
    had_tb = bool(conf.get("tb"))
    if bus == "tb":
        conf.setdefault("tb", {"ports": qdev_tb.DEFAULT_PORTS})
        bus = dev["bus"] = qdev_tb.free_port(conf)
    taken = next((d["id"] for d in conf["devices"] if d["bus"] == bus), None)
    if taken and bus != "pcie.0":
        raise QdevError(f"bus {bus} already holds device {taken}: a PCIe root port has one slot "
                        "(remove that device first, or give this one another bus)")
    conf["port_addr"] = port_addr or conf.get("port_addr", "0x08")
    # every check that can fail comes before the first change to the VM
    check_editable(vmid)
    snippets_dir()
    if plugin_kind(plugin) == "vhost-user-gpu":
        if addr:
            raise QdevError(f"{plugin} takes no slot of its own (--addr)")
        return add_vug_device(vmid, conf, cfg, dev, had_tb)
    clamp_to_fields(dev)
    if addr:
        dev.update(addr=addr, rom=rom or None, msg_timeout=msg_timeout, persistent=False)
        return add_boot_device(vmid, conf, cfg, dev)
    shared = needs_shared_memory(dev)
    if shared:
        shared_memory_groups(vmid, cfg)    # refuses NUMA/memory hot-plug without hugepages/virtiofs
    changed_port = False
    try:
        if bus == PORT_ID:
            changed_port = ensure_port_in_args(vmid, cfg, conf["port_addr"])
        elif qdev_tb.is_port(bus):
            changed_port = qdev_tb.ensure_bus(vmid, conf, cfg)
        ensure_hookscript(vmid, cfg, conf)
    except Exception:
        if bus == PORT_ID and changed_port:
            remove_port_from_args(vmid, vm_config(vmid))
        elif not had_tb:
            qdev_tb.purge(vmid, conf, vm_config(vmid))
        raise
    conf["devices"].append(dev)
    if shared:
        msgs += [f"note: {n}" for n in apply_vug_args(vmid, conf, vm_config(vmid), gpu_notes=False)]
    save_conf(conf)
    write_unit_env(vmid, dev)
    msgs.append(f"VM {vmid}: device {dev_id} ({plugin}) defined on bus {bus}")
    if vm_running(vmid) and shared and not running_memory_shared(vmid):
        msgs.append(f"{dev_id}: not hot-plugged - {plugin} works in the guest's memory, which the running VM does not "
                    "share yet: stop and start the VM (the hookscript starts and attaches the device then)")
    elif vm_running(vmid):
        msgs.append(attach(vmid, dev))
        if bus.startswith("qdev-tb") and is_arm_virt(cfg):
            import qdev_tb
            if qdev_tb.macos_guest(cfg):
                msgs.append("note: macOS on arm64 does not take hot-plugged devices (it leaves its ports' hot-plug "
                            "interrupts off): the guest sees this device after its next restart")
        if changed_port:
            msgs.append(f"note: root port {PORT_ID} was added to args; it appears at the next VM start" if bus == PORT_ID
                        else "note: the TB bus was added to the VM's args; it appears at the next VM start")
    else:
        msgs.append("VM is stopped: the device will be started and attached by the hookscript at VM start")
    return msgs

def add_vug_device(vmid: int, conf: dict, cfg: dict[str, str], dev: dict, had_tb: bool = True) -> list[str]:
    import qdev_tb
    dev.update(display=False, kms=None, persistent=False, extra=[])
    shared_memory_groups(vmid, cfg)        # refuses NUMA/memory hot-plug without hugepages/virtiofs
    had_devices = bool(conf["devices"])
    changed_port = False
    try:
        # the TB bus goes in front of args: its ports must exist before the GPU's -device
        if dev["bus"] == PORT_ID:
            changed_port = ensure_port_in_args(vmid, cfg, conf["port_addr"])
        elif qdev_tb.is_port(dev["bus"]):
            qdev_tb.ensure_bus(vmid, conf, cfg)
        ensure_hookscript(vmid, cfg, conf)
        conf["devices"].append(dev)
        notes = apply_vug_args(vmid, conf, vm_config(vmid))
    except Exception:
        conf["devices"] = [d for d in conf["devices"] if d["id"] != dev["id"]]
        try:
            fresh = vm_config(vmid)
            for pat in vug_patterns(dev["id"]):
                fresh["args"] = _drop(fresh.get("args", ""), pat)
            apply_vug_args(vmid, conf, fresh)  # puts back what this call replaced
            if changed_port:
                remove_port_from_args(vmid, vm_config(vmid))
            if not had_tb:
                qdev_tb.purge(vmid, conf, vm_config(vmid))
            if not had_devices:
                restore_hookscript(vmid, conf)
        except Exception as e:  # report the first error, not the cleanup's
            log(f"cleanup after a failed add: {e}")
        raise
    save_conf(conf)
    write_unit_env(vmid, dev)
    msgs = [f"VM {vmid}: GPU {dev['id']} ({dev['plugin']}) defined on bus {dev['bus']}"] + [f"note: {n}" for n in notes]
    msgs.append("the GPU is present from the next VM start" + (": stop and start the VM" if vm_running(vmid) else ""))
    return msgs

def add_boot_device(vmid: int, conf: dict, cfg: dict[str, str], dev: dict) -> list[str]:
    check_boot(vmid, conf, cfg, dev)
    if needs_shared_memory(dev):
        shared_memory_groups(vmid, cfg)    # refuses NUMA/memory hot-plug without hugepages/virtiofs
    had_devices = bool(conf["devices"])
    try:
        ensure_hookscript(vmid, cfg, conf)
        conf["devices"].append(dev)
        notes = apply_vug_args(vmid, conf, vm_config(vmid), gpu_notes=False)
    except Exception:
        conf["devices"] = [d for d in conf["devices"] if d["id"] != dev["id"]]
        if not had_devices:
            try:
                restore_hookscript(vmid, conf)
            except Exception as e:  # report the first error, not the cleanup's
                log(f"cleanup after a failed add: {e}")
        raise
    save_conf(conf)
    write_unit_env(vmid, dev)
    return ([f"VM {vmid}: device {dev['id']} ({dev['plugin']}) defined at slot {dev['addr']} of {BOOT_BUS}"]
            + [f"note: {n}" for n in notes]
            + ["the device is present from the next VM start" + (": stop and start the VM" if vm_running(vmid) else "")])

def update_device(vmid: int, dev_id: str, args: str | None = None, kms: str | None = None,
                  display: bool | None = None, persistent: bool | None = None,
                  extra: list[str] | None = None) -> list[str]:
    """Change a device's settings: kms '' removes the KMS output, None keeps a value; extra replaces the options."""
    conf = load_conf(vmid)
    dev = find_device(conf, dev_id)
    if not dev:
        raise QdevError(f"no device {dev_id} on VM {vmid}")
    new = dict(dev)
    if args is not None:
        new["args"] = args
    if kms is not None:
        new["kms"] = kms or None
    if display is not None:
        new["display"] = bool(display)
    if persistent is not None:
        new["persistent"] = bool(persistent)
    if extra is not None:
        if extra and dev_kind(dev) != "vfio-user":
            raise QdevError(f"{dev['plugin']} is not a qdev-host process: it takes no extra options")
        new["extra"] = list(extra)
        check_source_extras(vmid, conf, new)
    if dev_kind(dev) == "vfio-user":
        clamp_to_fields(new)
    validate_device(dev_id, new["plugin"], new.get("args", ""), new["bus"], new.get("kms"))
    if dev_kind(dev) == "tb":
        import qdev_tb
        if kms:
            raise QdevError(f"{dev['plugin']} has no KMS output")
        return qdev_tb.update(vmid, conf, dev, new["args"])
    replaced = lambda d: new if d["id"] == dev_id else d
    if dev_kind(dev) == "vhost-user-gpu":
        new.update(display=False, kms=None, persistent=False)
        check_editable(vmid)
        conf["devices"] = [replaced(d) for d in conf["devices"]]
        notes = apply_vug_args(vmid, conf, vm_config(vmid))
        save_conf(conf)
        write_unit_env(vmid, new)
        return ([f"VM {vmid}: GPU {dev_id} updated"] + [f"note: {n}" for n in notes] +
                ["the change applies at the next VM start" + (": stop and start the VM" if vm_running(vmid) else "")])
    if is_boot(new):
        # QEMU holds the device from its start: new settings, and a new process, come with the next one
        new["persistent"] = False
        check_editable(vmid)
        check_boot(vmid, conf, vm_config(vmid), new)
        conf["devices"] = [replaced(d) for d in conf["devices"]]
        notes = apply_vug_args(vmid, conf, vm_config(vmid), gpu_notes=False)
        save_conf(conf)
        write_unit_env(vmid, new)
        return ([f"VM {vmid}: device {dev_id} updated"] + [f"note: {n}" for n in notes] +
                ["the change applies at the next VM start" + (": stop and start the VM" if vm_running(vmid) else "")])
    # a vfio-user device gets a new process; a running VM sees an unplug and a replug
    notes = []
    if needs_shared_memory(new):
        # rewrites qdev-host's memory groups too (the form before 0.6.8 had the size in args)
        check_editable(vmid)
        conf["devices"] = [replaced(d) for d in conf["devices"]]
        notes = apply_vug_args(vmid, conf, vm_config(vmid), gpu_notes=False)
    running = vm_running(vmid)
    was_attached = running and device_present(vmid, dev_id)
    msgs = []
    if was_attached or process_active(vmid, dev_id):
        msgs.append(detach(vmid, dev, keep_process=False))
    conf["devices"] = [replaced(d) for d in conf["devices"]]
    save_conf(conf)
    write_unit_env(vmid, new)
    if running:
        msgs.append(attach(vmid, new))
    elif new.get("persistent"):
        start_process(vmid, new)
        msgs.append(f"{dev_id}: process started with the new settings")
    return ([f"VM {vmid}: device {dev_id} updated" + (", unplugged and plugged again" if was_attached else "")] + msgs
            + [f"note: {n}" for n in notes])

def remove_device(vmid: int, dev_id: str, keep_process: bool = False, purge_port: bool = False) -> list[str]:
    msgs = []
    conf = load_conf(vmid)
    dev = find_device(conf, dev_id)
    if not dev:
        raise QdevError(f"no device {dev_id} on VM {vmid}")
    check_editable(vmid)
    if dev_kind(dev) == "tb":
        import qdev_tb
        msgs += qdev_tb.remove(vmid, conf, dev)
    elif dev_kind(dev) == "vhost-user-gpu":
        running = vm_running(vmid)
        cfg = vm_config(vmid)
        for pat in vug_patterns(dev_id):
            cfg["args"] = _drop(cfg.get("args", ""), pat)
        conf["devices"] = [d for d in conf["devices"] if d["id"] != dev_id]
        apply_vug_args(vmid, conf, cfg)
        if running:
            msgs.append(f"{dev_id}: removed from the VM config; the running VM keeps the GPU until it stops")
        else:
            stop_process(vmid, dev_id, "vhost-user-gpu")
            msgs.append(f"{dev_id}: removed")
    elif is_boot(dev):
        running = vm_running(vmid)
        cfg = vm_config(vmid)
        cfg["args"] = _drop(cfg.get("args", ""), boot_pattern(dev_id))
        conf["devices"] = [d for d in conf["devices"] if d["id"] != dev_id]
        apply_vug_args(vmid, conf, cfg, gpu_notes=False)
        if running:
            msgs.append(f"{dev_id}: removed from the VM config; the running VM keeps the device until it stops")
        else:
            stop_process(vmid, dev_id)
            msgs.append(f"{dev_id}: removed")
    else:
        msgs.append(detach(vmid, dev, keep_process))
        conf["devices"] = [d for d in conf["devices"] if d["id"] != dev_id]
        if needs_shared_memory(dev) and has_qdev_mem(vm_config(vmid).get("args", "")):
            apply_vug_args(vmid, conf, vm_config(vmid))
    env = UNIT_DIR / f"{vmid}-{dev_id}.env"
    if env.exists() and not keep_process:
        env.unlink()
    if not conf["devices"] and not keep_process:
        cfg = vm_config(vmid)
        keep_hook = vm_settings(conf)      # the policies and the extra displays work through the hookscript
        if not keep_hook:
            restore_hookscript(vmid, conf)
        if purge_port:
            remove_port_from_args(vmid, vm_config(vmid))
            if conf.get("tb"):
                import qdev_tb
                qdev_tb.purge(vmid, conf, vm_config(vmid))
        if (conf.get("tb") and not purge_port) or keep_hook:
            # the bus stays in args: keep its settings for the files written at the next start
            if not keep_hook:
                conf["previous_hookscript"] = None
            save_conf(conf)
        else:
            conf_path(vmid).unlink(missing_ok=True)
        msgs.append(f"VM {vmid}: no devices left, hookscript " +
                    ("kept for the VM's policies or displays" if keep_hook else "restored") +
                    (", root port and TB bus removed from args" if purge_port else
                     " (root port and TB bus kept in args; --purge-port removes them)"))
    else:
        save_conf(conf)
    return msgs

def vm_settings(conf: dict) -> bool:
    """The VM's file holds settings of the VM itself, which outlive its last device."""
    return (conf.get("reboot_policy", "reset") != "reset" or conf.get("powerdown_policy", "none") != "none"
            or bool(conf.get("displays")))

def remove_bus(vmid: int) -> list[str]:
    """Take the TB bus, and the root port of versions before 0.6.0, out of a VM without devices on them."""
    import qdev_tb
    conf = load_conf(vmid)
    users = [d["id"] for d in conf["devices"] if qdev_tb.is_port(d.get("bus", "")) or d.get("bus") == PORT_ID]
    if users:
        raise QdevError(f"remove the devices on the bus first: {', '.join(users)}")
    check_editable(vmid)
    remove_port_from_args(vmid, vm_config(vmid))
    qdev_tb.purge(vmid, conf, vm_config(vmid))
    if conf["devices"] or vm_settings(conf):
        save_conf(conf)
    else:
        if vm_config(vmid).get("hookscript", "").endswith("/" + HOOK_NAME):
            restore_hookscript(vmid, conf)      # else the last device's removal has restored the VM's own already
        conf_path(vmid).unlink(missing_ok=True)
    return [f"VM {vmid}: TB bus removed from args" +
            (": the running VM keeps it until it stops" if vm_running(vmid) else "")]

def runtime_disks(vmid: int) -> list[dict]:
    import qdev_tb
    try:
        return qdev_tb.blk_list(vmid)
    except (QdevError, OSError, ValueError) as e:       # the rest of the panel does not depend on it
        log(f"VM {vmid}: runtime disks: {e}")
        return []

def describe_policies(vmid: int, conf: dict, cfg: dict[str, str]) -> dict:
    args = cfg.get("args", "")
    return {"reboot": {"policy": conf.get("reboot_policy", "reset"), "args": args_reboot_policy(args, vmid),
                       "live": live_reboot_policy(vmid)},
            "powerdown": {"policy": conf.get("powerdown_policy", "none"), "args": args_powerdown_policy(args, vmid),
                          "live": live_powerdown_policy(vmid), "keys": conf.get("powerdown_keys") or "",
                          "hold_ms": conf.get("powerdown_hold_ms", 200)}}

def describe_vm(vmid: int) -> dict:
    """Everything the UI needs for one VM: devices with live state, plugins, KMS outputs."""
    node = vm_node(vmid)
    me = local_node()
    if node and node != me:
        return {"vmid": vmid, "node": node, "local": False, "devices": []}
    conf = load_conf(vmid)
    cfg = read_vm_config(vmid)
    running = vm_running(vmid)
    present: dict[str, str] = {}
    buses: set[str] = set()
    if running:
        for d in pci_devices(vmid):
            if d["qdev_id"]:
                present[d["qdev_id"]] = f"{d['bus']:02x}:{d['slot']:02x}.0"
                buses.add(d["qdev_id"])
    devices = []
    mismatch = shared_memory_mismatch(cfg)
    import qdev_tb
    tb_info, tb_where = qdev_tb.describe(vmid, conf, cfg, running)
    for d in conf["devices"]:
        kind = dev_kind(d)
        if kind == "tb":
            attached = d["id"] in tb_where
            target = d["bus"] in present or d["bus"] in tb_where
            devices.append({**{k: d.get(k) for k in ("id", "plugin", "args", "bus", "display", "kms", "persistent")},
                            "kind": kind, "state": "attached" if attached else "stopped", "process_active": False,
                            "pci": present.get(d["id"]),
                            # a USB device whose controller is detached waits for the controller, not a restart
                            "needs_restart": bool(running and not attached and not target and qdev_tb.is_port(d["bus"])),
                            "warning": None})
            continue
        active = process_active(vmid, d["id"], kind)
        if d["id"] in present:
            state = "attached"
        elif active:
            state = "process"
        else:
            state = "stopped"
        restart = (d["id"] not in present) if kind == "vhost-user-gpu" or is_boot(d) else (d["bus"] not in buses)
        rest, options = split_extra(d.get("extra"))
        devices.append({**{k: d.get(k) for k in ("id", "plugin", "args", "bus", "display", "kms", "persistent")},
                        "kind": kind, "state": state, "process_active": active, "pci": present.get(d["id"]),
                        "addr": d.get("addr"), "rom": d.get("rom"),
                        "needs_restart": bool(running and restart), "extra": " ".join(rest), "options": options,
                        "warning": mismatch if kind == "vhost-user-gpu" else None})
    return {"vmid": vmid, "node": me, "local": True, "running": running, "q35": is_pcie_machine(cfg),
            "machine": cfg.get("machine", ""), "port_addr": conf.get("port_addr", "0x08"),
            "port_in_args": f"id={PORT_ID}" in cfg.get("args", ""), "port_in_vm": PORT_ID in buses,
            "hookscript": cfg.get("hookscript"), "devices": devices, "tb": tb_info,
            "blk": runtime_disks(vmid) if tb_info["in_vm"] else [],
            "policies": describe_policies(vmid, conf, cfg), "displays": describe_displays(vmid, conf),
            "host_options": HOST_OPTIONS,
            "plugins": list_plugins(), "kms_outputs": list_kms_outputs(), "render_nodes": list_render_nodes()}


def migrate_memory_args() -> list[str]:
    """Args of qdev-host VMs on this node that still carry the memfd object with its size (before 0.6.8)
    get the -readconfig form; run by the package on upgrade.  Running VMs take it at their next start."""
    out = []
    for path in sorted(CONF_DIR.glob("*.json")):
        try:
            vmid = int(path.stem)
            cfg = vm_config(vmid)
        except (ValueError, QdevError, OSError):
            continue
        args = cfg.get("args", "")
        obj = _find(args, SHARED_MEM_OBJECT)
        if not obj:
            continue
        try:
            write_mem_cfg(vmid, cfg)
        except QdevError as e:
            out.append(f"VM {vmid}: shared memory args kept ({e})")
            continue
        qm_set(vmid, "args", args.replace(obj, f"-readconfig {mem_cfg_path(vmid)}", 1))
        out.append(f"VM {vmid}: shared memory backend now follows the VM's memory ({vm_memory(cfg)} MiB)")
    return out
