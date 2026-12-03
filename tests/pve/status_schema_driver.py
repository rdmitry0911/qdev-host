#!/usr/bin/env python3
"""Exercise the production KMS status parser; native caller asserts the terminal."""
import os
import sys

sys.path.insert(0, os.path.abspath("pve"))
import qdev_pve as q

attached = ("ok attached /dev/dri/card7:DP-1 status=connected mode=64x48@60 exact=1 path=copy zc=none "
            "setup=none follow=0 size_owner=0 copy=0 take_console=0 legacy=0 flips=0 gen=7 attaches=1 detaches=0")
detached = "ok detached gen=7 attaches=1 detaches=1"
scenario = sys.argv[1]
replies = {
    "valid_attached": attached,
    "valid_detached": detached,
    "valid_true": attached.replace("follow=0", "follow=1").replace("copy=0", "copy=1")
                          .replace("take_console=0", "take_console=1").replace("legacy=0", "legacy=1"),
    "valid_u64_max": detached.replace("gen=7", "gen=18446744073709551615"),
    "dup_gen": attached + " gen=8",
    "dup_equal_gen": detached + " gen=7",
    "dup_follow": attached + " follow=1",
    "dup_unknown": attached + " extension=1 extension=2",
    "reserved_attached": attached + " attached=0",
    "reserved_spec": attached + " spec=other",
    "invalid_follow": attached.replace("follow=0", "follow=2"),
    "invalid_copy": attached.replace("copy=0", "copy=yes"),
    "invalid_console": attached.replace("take_console=0", "take_console=-1"),
    "invalid_legacy": attached.replace("legacy=0", "legacy=unknown"),
    "missing_legacy": attached.replace(" legacy=0", ""),
    "missing_gen": detached.replace(" gen=7", ""),
    "unicode_gen": detached.replace("gen=7", "gen=\u00b2"),
    "overflow_gen": detached.replace("gen=7", "gen=18446744073709551616"),
}
try:
    st = q.parse_kms_status(replies[scenario])
    print("OK attached=%s gen=%s" % (st["attached"], st["gen"]))
except q.QdevError as exc:
    print("ERROR " + str(exc))
