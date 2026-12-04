#!/usr/bin/env python3
"""Exercise the production move's post-live persistence errors with scoped doubles."""
import json
import os
import sys

sys.path.insert(0, os.path.abspath("pve"))
import qdev_pve as q
from config_sandbox import isolate
from contextlib import nullcontext
_sandbox = isolate(q)
q._admit_status = lambda cp, prefix: nullcontext((q.display_status(cp, prefix), None))

scenario = sys.argv[1]
spec = "/dev/dri/card7:DP-1"
same_vm = scenario in ("same_removed", "same_json")
saved = {"A": None if scenario == "unsaved_destination" else spec, "B": None}
state = {"A": True, "B": False, "writes": []}
q.display_device = lambda vmid, dev_id: ({}, {"id": dev_id or "pvg0"})
q.device_control = lambda vmid, dev_id: ("A" if dev_id == "src" else "B") if same_vm else ("A" if vmid == 145 else "B")
q.kms_prefix = lambda cp: "kms"

def status(cp, prefix=None):
    if not state[cp]:
        return {"attached": False, "gen": 0}
    return {"attached": True, "spec": spec, "gen": 3, "legacy": "0", "follow": "0", "copy": "0", "take_console": "0"}

def detach(cp, **kwargs):
    state[cp] = False
    return "ok detached card7:DP-1"

def attach(cp, output, *args, **kwargs):
    state[cp] = True
    return "ok attached card7:DP-1 64x48@60 exact copy"

def persist(vmid, dev_id, output, **kwargs):
    side = "A" if vmid == 145 else "B"
    state["writes"].append(side)
    if side == "B" and scenario == "unsaved_destination":
        raise OSError("destination write refused")
    if side == "B" and scenario == "removed_destination":
        raise q.QdevError("VM 103 has no device pvg0 any more")
    if side == "A" and scenario == "source_clear":
        raise OSError("source write refused")
    if side == "B" and scenario == "destination_json":
        raise json.JSONDecodeError("invalid destination config", "x", 0)
    if side == "A" and scenario == "source_json":
        raise json.JSONDecodeError("invalid source config", "x", 0)
    saved[side] = output

q.display_status = status
q.display_detach = detach
q.display_attach = attach
q._persist_kms = persist
def load_config(vmid):
    if scenario == "same_json":
        raise json.JSONDecodeError("invalid same-VM config", "x", 0)
    return {"vmid": vmid, "devices": [{"id": "src"}]}

q.load_conf = load_config
try:
    if same_vm:
        print("RETURN", q.display_move(145, 145, "src", "dst"))
    else:
        print("RETURN", q.display_move(145, 103))
except q.QdevError as exc:
    print("ERROR", exc)
except Exception as exc:
    print("EXCEPTION", type(exc).__name__, str(exc))
print("LIVE", "A=" + str(state["A"]), "B=" + str(state["B"]))
print("SAVED", "A=" + str(saved["A"]), "B=" + str(saved["B"]))
print("WRITES", ",".join(state["writes"]))
