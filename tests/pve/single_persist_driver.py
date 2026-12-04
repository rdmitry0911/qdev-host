#!/usr/bin/env python3
"""Expose standalone attach/detach observations to the native assertion harness."""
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
is_attach = scenario.startswith("attach_")
persist = not scenario.endswith("_no_persist")
spec = "/dev/dri/card7:DP-1"
state = {"attached": not is_attach, "writes": 0}

q.display_device = lambda vmid, dev_id: ({}, {"id": "pvg0"})
q.device_control = lambda vmid, dev_id: "device-double"
q.kms_prefix = lambda cp: "kms"
q.display_status = lambda cp, prefix=None: {"attached": state["attached"], "spec": spec, "gen": 3}

def attach(cp, output, *args, **kwargs):
    state["attached"] = True
    return "ok attached card7:DP-1 64x48@60 exact copy"

def detach(cp, *args, **kwargs):
    state["attached"] = False
    if scenario == "detach_degraded":
        return ("ok detached-degraded card7:DP-1 restore refused: cursor=0 crtc=0 dpms=EIO "
                "(master dropped, the card is free)")
    return "ok detached card7:DP-1"

def persist_config(vmid, dev_id, output, **kwargs):
    state["writes"] += 1
    if scenario.endswith("_missing"):
        raise q.QdevError("device disappeared")
    if scenario.endswith("_json"):
        raise json.JSONDecodeError("invalid config", "x", 0)
    raise OSError("disk refused")

q.display_attach = attach
q.display_detach = detach
q._persist_kms = persist_config
try:
    result = (q.display_attach_vm(145, None, spec, persist=persist) if is_attach
              else q.display_detach_vm(145, None, persist=persist))
    print("RETURN", repr(result))
except Exception as exc:
    print("ERROR", type(exc).__name__, str(exc))
print("LIVE", "attached=" + str(state["attached"]))
print("WRITES", state["writes"])
