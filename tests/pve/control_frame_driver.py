#!/usr/bin/env python3
"""Exercise the production client; a native socket peer checks its observed terminal."""
import os
import sys

sys.path.insert(0, os.path.abspath("pve"))
import qdev_pve as q

try:
    if sys.argv[2] == "status":
        st = q.display_status(sys.argv[1], prefix="kms")
        print("OK detached=%s gen=%s" % (not st["attached"], st["gen"]))
    else:
        print("OK " + q.display_attach(sys.argv[1], "/dev/dri/card7:DP-1", prefix="kms", timeout=2))
except q.KmsUnknown as exc:
    print("UNKNOWN " + str(exc))
except q.QdevError as exc:
    print("ERROR " + str(exc))
