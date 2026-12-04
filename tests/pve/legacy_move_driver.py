#!/usr/bin/env python3
"""Drive the real display_move with scoped device doubles; native caller checks the observations."""
import os
import sys

sys.path.insert(0, os.path.abspath("pve"))
import qdev_pve as q
from config_sandbox import isolate
from contextlib import nullcontext
_sandbox = isolate(q)
q._admit_status = lambda cp, prefix: nullcontext((q.display_status(cp, prefix), None))

scenario = sys.argv[1]
state = {"source": True, "calls": [], "generation": 3}
spec = "/dev/dri/card7:DP-1"

q.display_device = lambda vmid, dev_id: ({}, {"id": "pvg0"})
q.device_control = lambda vmid, dev_id: "A" if vmid == 145 else "B"
q.kms_prefix = lambda cp: "kms"

def status(cp, prefix=None):
    if cp == "B" or not state["source"]:
        return {"attached": False, "gen": state["generation"] if cp == "A" else 0}
    result = {"attached": True, "spec": spec, "gen": state["generation"],
              "copy": "0", "follow": "0", "take_console": "0"}
    if scenario != "missing":
        result["legacy"] = {"legacy": "1", "invalid": "bogus", "strict": "0"}[scenario]
    return result

def detach(cp, **kwargs):
    state["calls"].append("detach:" + cp)
    state["source"] = False
    state["generation"] += 1
    return "ok detached card7:DP-1"

def attach(cp, output, *args, **kwargs):
    state["calls"].append("attach:" + cp)
    if cp == "B":
        raise q.QdevError("destination refused")
    state["source"] = True
    return "ok attached card7:DP-1"

q.display_status = status
q.display_detach = detach
q.display_attach = attach
try:
    print("RETURN", q.display_move(145, 103, persist=False))
except q.QdevError as exc:
    print("ERROR", exc)
print("CALLS", ",".join(state["calls"]))
print("SOURCE", "attached" if state["source"] else "detached")
