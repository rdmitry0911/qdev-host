#!/usr/bin/env python3
"""Exercise production move reconciliation with scoped status/control/config doubles."""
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
state = {"A": True, "B": False, "a_gen": 3, "calls": [], "writes": [], "actor": "none"}
q.display_device = lambda vmid, dev_id: ({}, {"id": "pvg0"})
q.device_control = lambda vmid, dev_id: "A" if vmid == 145 else "B"
q.kms_prefix = lambda cp: "kms"

def status(cp, prefix=None):
    if not state[cp]:
        return {"attached": False, "gen": state["a_gen"] if cp == "A" else 0}
    opts = {"copy": "0", "follow": "0", "take_console": "0", "legacy": "0"}
    if cp == "B" and scenario.startswith("dest_") and scenario not in ("dest_match", "dest_competitor_same"):
        opts[scenario.removeprefix("dest_")] = "1"
    if cp == "A" and scenario == "rollback_copy" and state["a_gen"] > 3:
        opts["copy"] = "1"
    return {"attached": True, "spec": spec, "gen": state["a_gen"] if cp == "A" else 1, **opts}

def detach(cp, **kwargs):
    state["calls"].append("detach:" + cp)
    state[cp] = False
    state["a_gen"] += 1
    return "ok detached card7:DP-1"

def attach(cp, output, *args, **kwargs):
    state["calls"].append("attach:" + cp)
    if cp == "B" and scenario == "rollback_copy":
        raise q.QdevError("destination refused")
    if cp == "B":
        # This label is for the native oracle; the client sees identical status and reply in both cases.
        state["actor"] = "competitor" if scenario == "dest_competitor_same" else "requested"
    state[cp] = True
    if cp == "A":
        state["a_gen"] += 1
    raise q.KmsUnknown("reply lost")

q.display_status = status
q.display_detach = detach
q.display_attach = attach
q._persist_kms = lambda vmid, *a, **kw: state["writes"].append("A" if vmid == 145 else "B")
try:
    q.display_move(145, 103)
    print("OK")
except q.QdevError as exc:
    print("ERROR", exc)
print("CALLS", ",".join(state["calls"]))
print("WRITES", ",".join(state["writes"]))
print("ACTOR", state["actor"])
