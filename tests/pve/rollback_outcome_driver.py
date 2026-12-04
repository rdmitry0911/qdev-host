#!/usr/bin/env python3
"""Exercise real move failure reporting with scoped device/status doubles."""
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
other = "/dev/dri/card9:HDMI-A-1"
state = {"source": spec, "calls": [], "gen": 3}
q.display_device = lambda vmid, dev_id: ({}, {"id": "pvg0"})
q.device_control = lambda vmid, dev_id: "A" if vmid == 145 else "B"
q.kms_prefix = lambda cp: "kms"

def status(cp, prefix=None):
    if cp == "B" or state["source"] is None:
        return {"attached": False, "gen": state["gen"] if cp == "A" else 0}
    return {"attached": True, "spec": state["source"], "gen": state["gen"], "legacy": "0",
            "follow": "0", "copy": "0", "take_console": "0"}

def detach(cp, **kwargs):
    state["calls"].append("detach:" + cp)
    state["source"] = None
    state["gen"] += 1
    return "ok detached card7:DP-1"

def attach(cp, output, *args, **kwargs):
    state["calls"].append("attach:" + cp)
    if cp == "B":
        raise q.QdevError("destination refused")
    if scenario == "refused":
        raise q.QdevError("rollback refused")
    if scenario == "lost_different":
        state["source"] = other
    raise q.KmsUnknown("rollback reply lost")

q.display_status = status
q.display_detach = detach
q.display_attach = attach
try:
    print("RETURN", q.display_move(145, 103, persist=False))
except q.QdevError as exc:
    print("ERROR", exc)
print("CALLS", ",".join(state["calls"]))
