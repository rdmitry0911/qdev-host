#!/usr/bin/env python3
"""Feed the real binding's reply into the production PVE attach/persist control path."""
import os
import sys

sys.path.insert(0, os.path.abspath("pve"))
import qdev_pve as q

saved = []
q.display_device = lambda vmid, dev_id: ({}, {"id": "pvg0"})
q.device_control = lambda vmid, dev_id: "device-double"
q.kms_prefix = lambda cp: "kms"
q.control_cmd = lambda *a, **kw: sys.argv[1]
q._persist_kms = lambda vmid, dev_id, spec, **kw: saved.append((vmid, dev_id, spec))
try:
    q.display_attach_vm(145, None, "/dev/dri/card7:DP-1")
    if saved == [(145, "pvg0", "/dev/dri/card7:DP-1")]:
        print("SAVED /dev/dri/card7:DP-1")
    else:
        print("WRONG SAVE", saved)
except q.QdevError as exc:
    print("ERROR", exc, "SAVED", saved)
