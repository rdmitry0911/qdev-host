#!/usr/bin/env python3
"""Exercise the real PVE mutation client against the native binding socket fixture."""
import os
import sys

sys.path.insert(0, os.path.abspath("pve"))
import qdev_pve as q

path, scenario = sys.argv[1:]
try:
    if scenario == "degraded":
        result = q.display_detach(path, prefix="kms", gen=1, expected_spec="/dev/dri/card7:DP-1")
    else:
        result = q.display_attach(path, "/dev/dri/card7:DP-1", prefix="kms", gen=0)
    print("SUCCESS " + result)
except q.KmsUnknown as exc:
    print("UNKNOWN " + str(exc))
except q.QdevError as exc:
    print("REFUSED " + str(exc))
