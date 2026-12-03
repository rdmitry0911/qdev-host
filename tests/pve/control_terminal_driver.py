#!/usr/bin/env python3
"""Exercise production KMS mutation terminal checks with a scoped reply double."""
import os
import sys

sys.path.insert(0, os.path.abspath("pve"))
import qdev_pve as q

ok = "ok attached card7:DP-1 64x48@60 exact copy"
blank = "ok attached card7:DP-1 no-scanout (mode set with the first frame)"
degraded = ("ok detached-degraded card7:DP-1 restore refused: cursor=0 crtc=EACCES dpms=0 "
            "(master dropped, the card is free)")
cases = {
    "attach_copy": ("attach", False, ok),
    "attach_zero_copy": ("attach", False, "ok attached card7:DP-1 800x600@60 centered zero-copy"),
    "attach_blank": ("attach", False, blank),
    "follow_queued": ("attach", True, ok + " follow 64x48@60.000 queued"),
    "follow_unchanged": ("attach", True, ok + " follow 64x48@60.000 unchanged"),
    "follow_unsupported": ("attach", True, ok + " follow unsupported (the device has no ui_info)"),
    "follow_no_mode": ("attach", True, ok + " follow refused: the monitor lists no progressive mode"),
    "follow_range": ("attach", True, ok + " follow 64x48 refused: refresh -1.000 Hz out of range"),
    "follow_refused": ("attach", True, ok + " follow 64x48@60.000 refused: Device or resource busy (the guest size stays free)"),
    "detach": ("detach", False, "ok detached card7:DP-1"),
    "detach_flip": ("detach", False, "ok detached card7:DP-1 (1 flip in flight abandoned)"),
    "detach_degraded": ("detach", False, degraded),
    "detach_degraded_flips": ("detach", False, degraded + " (2 flips in flight abandoned)"),
    "detach_degraded_numeric": ("detach", False, degraded.replace(
        "cursor=0 crtc=EACCES dpms=0", "cursor=512 crtc=513 dpms=514")),
    "detach_degraded_mixed": ("detach", False, degraded.replace("cursor=0", "cursor=512")),
    "detach_degraded_int_max": ("detach", False, degraded.replace("cursor=0", "cursor=2147483647")),
    "refusal": ("attach", False, "err device busy"),
    "attach_prefix": ("attach", False, "ok attached card7:DP-1"),
    "attach_partial_mode": ("attach", False, "ok attached card7:DP-1 64x48@60 exact"),
    "attach_invalid_path": ("attach", False, "ok attached card7:DP-1 64x48@60 exact invisible"),
    "attach_partial_blank": ("attach", False, "ok attached card7:DP-1 no-scanout"),
    "attach_wrong_connector": ("attach", False, "ok attached card7:DP-2 64x48@60 exact copy"),
    "attach_unexpected_suffix": ("attach", False, ok + " arbitrary"),
    "follow_missing": ("attach", True, ok),
    "follow_partial": ("attach", True, ok + " follow 64x48@60.000"),
    "follow_unrequested": ("attach", False, ok + " follow 64x48@60.000 queued"),
    "detach_token": ("detach", False, "ok detached x"),
    "detach_partial_identity": ("detach", False, "ok detached card7:"),
    "detach_junk": ("detach", False, "ok detached card7:DP-1 arbitrary"),
    "detach_degraded_missing": ("detach", False, "ok detached-degraded card7:DP-1"),
    "detach_degraded_partial": ("detach", False, degraded.split(" (master")[0]),
    "detach_degraded_negative": ("detach", False, degraded.replace("cursor=0", "cursor=-1")),
    "detach_degraded_leading_zero": ("detach", False, degraded.replace("cursor=0", "cursor=0512")),
    "detach_degraded_overflow": ("detach", False, degraded.replace("cursor=0", "cursor=2147483648")),
    "detach_degraded_long": ("detach", False, degraded.replace("cursor=0", "cursor=99999999999")),
}
verb, follow, reply = ("detach", False, sys.argv[2]) if sys.argv[1] == "actual_detach" else cases[sys.argv[1]]
q.control_cmd = lambda *a, **kw: reply
try:
    if verb == "attach":
        q.display_attach("double", "/dev/dri/card7:DP-1", follow=follow, prefix="kms")
    else:
        q.display_detach("double", prefix="kms")
    print("OK " + reply)
except q.KmsUnknown as exc:
    print("UNKNOWN " + str(exc))
except q.QdevError as exc:
    print("ERROR " + str(exc))
