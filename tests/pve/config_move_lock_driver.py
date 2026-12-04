#!/usr/bin/env python3
"""Schedule a production two-VM move against another current config writer."""
import os
import sys
import tempfile
import threading
from contextlib import nullcontext
from pathlib import Path

sys.path.insert(0, os.path.abspath("pve"))
import qdev_pve as q
import config_lock_trace as lock_trace
q._admit_status = lambda cp, prefix: nullcontext((q.display_status(cp, prefix), None))

scenario = sys.argv[1]
spec = "/dev/dri/card7:DP-1"
with tempfile.TemporaryDirectory(prefix="pve-config-move-") as temp:
    q.CONF_DIR = Path(temp)
    q.UNIT_DIR = Path(temp)
    for vmid in (145, 103):
        q.save_conf({"vmid": vmid, "port_addr": "0x08", "previous_hookscript": None,
                     "devices": [{"id": "pvg0", "plugin": "mock", "args": "old", "bus": "pcie.0",
                                  "display": False, "kms": spec if vmid == 145 else None,
                                  "persistent": False, "extra": []}]})
    q.plugin_fields = lambda _: {"kms": True, "display": True, "persistent": True}
    q.device_control = lambda vmid, dev_id: "A" if vmid == 145 else "B"
    q.kms_prefix = lambda cp: "kms"
    q.validate_device = lambda *a: None
    q.needs_shared_memory = lambda *a: False
    q.vm_running = lambda *a: False
    q.process_active = lambda *a: False
    q.write_unit_env = lambda *a: None
    q.check_editable = lambda *a: None
    q.vm_config = lambda *a: {}
    q.detach = lambda *a: "detached"
    q.restore_hookscript = lambda *a: None
    live = {"A": True, "B": False}
    q.display_status = lambda cp, prefix=None: ({"attached": True, "spec": spec, "gen": 3,
                                                "legacy": "0", "follow": "0", "copy": "0", "take_console": "0"}
                                               if live[cp] else {"attached": False, "gen": 0})
    def detach(cp, *a, **k):
        live[cp] = False
        return "ok detached card7:DP-1"
    def attach(cp, *a, **k):
        live[cp] = True
        return "ok attached card7:DP-1 64x48@60 exact copy"
    q.display_detach = detach
    q.display_attach = attach

    orig_load = q.load_conf
    ready, writer_started, writer_done, progress = (threading.Event() for _ in range(4))
    result = {"move": "not-run", "writer": "not-run", "writer_completed_during_read": False,
              "writer_lock": "none"}
    destination_reads = 0

    def report_lock(status):
        result["writer_lock"] = status
        progress.set()

    lock_trace.trace_flock(report_lock, lambda: threading.current_thread().name == "writer")
    def observed_load(vmid):
        global destination_reads
        conf = orig_load(vmid)
        if threading.current_thread().name == "move" and vmid == 103:
            destination_reads += 1
            if destination_reads == 2:  # the actual B persistence read, before its save
                ready.set()
                if not writer_started.wait(3):
                    raise RuntimeError("writer did not start")
                if not progress.wait(5):
                    raise RuntimeError("writer neither reached the lock nor completed")
                result["writer_completed_during_read"] = writer_done.is_set()
        return conf
    q.load_conf = observed_load

    def move():
        try:
            q.display_move(145, 103, "pvg0", "pvg0")
            result["move"] = "ok"
        except Exception as exc:
            result["move"] = type(exc).__name__ + ":" + str(exc)
    def writer():
        writer_started.set()
        try:
            if scenario == "destination_update":
                q.update_device(103, "pvg0", args="new")
            elif scenario == "source_remove":
                q.remove_device(145, "pvg0")
            else:
                raise RuntimeError("unknown scenario")
            result["writer"] = "ok"
        except Exception as exc:
            result["writer"] = type(exc).__name__ + ":" + str(exc)
        finally:
            writer_done.set()
            progress.set()

    a = threading.Thread(target=move, name="move", daemon=True)
    a.start()
    if not ready.wait(3):
        print("SCHEDULER move did not reach destination persistence", flush=True)
        sys.exit(2)
    b = threading.Thread(target=writer, name="writer", daemon=True)
    b.start()
    a.join(5)
    b.join(5)
    if a.is_alive() or b.is_alive():
        print("SCHEDULER writer did not finish", flush=True)
        sys.exit(2)
    src = q.find_device(orig_load(145), "pvg0")
    dst = q.find_device(orig_load(103), "pvg0")
    print("RESULT move=" + result["move"] + " writer=" + result["writer"])
    print("ORDER writer_completed_during_read=" + str(result["writer_completed_during_read"]))
    print("LOCK writer=" + result["writer_lock"])
    print("OBS source=" + ("present" if src else "absent"))
    print("OBS dest_args=" + str(dst.get("args") if dst else None))
    print("OBS dest_kms=" + str(dst.get("kms") if dst else None))
