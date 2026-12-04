#!/usr/bin/env python3
"""Exercise the real PVE detach consumers using scoped status/socket/config doubles."""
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
wrong = "wrong" in scenario
standalone = "standalone" in scenario
degraded = "degraded" in scenario
identity = "card8:DP-2" if wrong else "card7:DP-1"
reply = "ok detached " + identity
if degraded:
    reply = ("ok detached-degraded " + identity + " restore refused: cursor=512 crtc=0 dpms=EIO "
             "(master dropped, the card is free)")
calls = []
q.display_device = lambda vmid, dev_id: ({}, {"id": "pvg0"})
q.device_control = lambda vmid, dev_id: "A" if vmid == 145 else "B"
q.kms_prefix = lambda cp: "kms"
q.display_status = lambda cp, prefix=None: ({"attached": True, "spec": spec, "gen": 3, "legacy": "0",
                                             "follow": "0", "copy": "0", "take_console": "0"}
                                            if cp == "A" else {"attached": False, "gen": 0})
def control(cp, line, timeout=5.0):
    calls.append("control:" + line)
    return reply
q.control_cmd = control
q._tagged_control = lambda cp, prefix, line, timeout, expected_peer=None, ok_re=None: control(cp, line, timeout)

def attach(cp, output, *args, **kwargs):
    calls.append("attach:" + cp)
    return "ok attached card7:DP-1 64x48@60 exact copy"
q.display_attach = attach
q._persist_kms = lambda *a, **kw: calls.append("save")
try:
    if standalone:
        q.display_detach_vm(145, None)
    else:
        q.display_move(145, 103, persist=False)
    print("OK")
except q.QdevError as exc:
    print("ERROR", exc)
print("CALLS", ",".join(calls))
