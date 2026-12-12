#!/usr/bin/python3 -I
"""L126 R3 offline harness: the control server of the qdev-host stand-in (NOT qdev-host).  Replies in qdev-host's line
shapes (plugins/uniq-vgpu control verbs, 3188f8e/ea1ad23): `stats` -> "ok seq=N mode=standby ... irqs=I irqs_dropped=0
... intx_trigger_index=<route> intx_line_gen=G intx_fail_total=F intx_fail_open=0 ... cpu_s=0.0"; `frame` -> "ok <seq>
2880x1800 stride 11520 format 0x34325241" or "ok <seq> off".  Appends one route line, then raise_irq lines in the
qdev-host shape (B, the 3188f8e plugin, adds mapper_reasserts) to $DBL_ST/journal-<ppid>.txt every 0.1 s (R7: and a
display_sleep asleep/awake line when the display state file changes).  Scenario
state (files under $DBL_ST): display (on/off), gen, fail_total, route, rate, stats.omit (a token to drop), raise.stop.
R8 hooks: display.nojournal = "all" (no display_sleep line) or "on"/"off" (that edge's line dropped; R11: "off@K" /
"on@K" = dropped from that state's K-th edge on, e.g. off@2 keeps cycle 0's asleep edge and drops cycle 1's); display.repeat
(exists) = while asleep, the plugin's repeated-sleep line (", already asleep", uniq-vgpu.c pvg_display_sleep) every 1 s.
R9 hook: frame.fail (exists) = the next `frame` gets an error reply and the file is removed (one failed read).
R10 hooks: the plugin's intx_init line first; init.silent, init.mode (auto), route.silent (see journal())."""
import os
import socket
import sys
import threading
import time

ST = os.environ["DBL_ST"]
LIS = socket.socket(fileno=int(sys.argv[1]))
B = "qdev3188f8e" in sys.argv[2]
PP = os.getppid()
J = os.path.join(ST, f"journal-{PP}.txt")
seq = 0
lock = threading.Lock()
cnt = {"N": 0, "A": 0, "R": 0, "M": 0, "irqs": 0}


def rd(name, default):
    try:
        with open(os.path.join(ST, name)) as f:
            return f.read().strip() or default
    except OSError:
        return default


def journal():
    with open(J, "a", buffering=1) as f:
        # R10: the plugin's init line first (uniq-vgpu.c ea1ad23 l.3598 / 3188f8e l.3678: INTx-only mode, or auto with
        # MSI); hooks init.silent (no init line), init.mode = auto (the auto-mode text), route.silent (no route line:
        # the shape of the R9 window's A1 boot journal, where the trigger index was recorded silently)
        if not os.path.exists(os.path.join(ST, "init.silent")):
            f.write("[uniq-vgpu-ml] intx_init OK, INTA# level (irq=%s)\n" % (
                "auto: MSI once the guest enables it" if rd("init.mode", "intx") == "auto" else "intx, no MSI capability"))
        if not os.path.exists(os.path.join(ST, "route.silent")):
            f.write(f"[uniq-vgpu-ml] irq: the client now triggers {rd('route', 'intx')} (mode 1)\n")
        acc = 0.0
        disp = rd("display", "on")
        rep = 0.0
        seen = {"on": 0, "off": 0}
        while True:
            time.sleep(0.1)
            # R7 (W): a change of the stand-in display state is logged in the plugin's display_sleep line shapes
            # (plugins/uniq-vgpu/uniq-vgpu.c pvg_log, ea1ad23 / 3188f8e)
            d = rd("display", "on")
            if d != disp:
                disp = d
                rep = time.time() + 1.0
                seen[d] = seen.get(d, 0) + 1
                nj, _, nk = rd("display.nojournal", "").partition("@")
                if not (nj == "all" or (nj == d and seen[d] >= int(nk or 1))):
                    f.write("[uniq-vgpu-ml] display_sleep: display 0 asleep (front 2): scanout disabled until the wake\n"
                            if d == "off" else
                            "[uniq-vgpu-ml] display_sleep: display 0 awake (mode 2880x1800, front 2): scanout enabled again\n")
            elif d == "off" and os.path.exists(os.path.join(ST, "display.repeat")) and time.time() >= rep:
                rep = time.time() + 1.0         # R8: a sleep message while asleep (the plugin's repeated asleep line)
                f.write("[uniq-vgpu-ml] display_sleep: display 0 asleep (front 2, already asleep): scanout disabled "
                        "until the wake\n")
            if os.path.exists(os.path.join(ST, "raise.stop")):
                continue
            rate = float(rd(f"rate.{'B' if B else 'A'}", rd("rate", "0.85")))
            with lock:
                cnt["N"] += 60
                acc += 60 * rate
                cnt["A"] = int(acc)
                cnt["R"] += 6
                cnt["M"] += 2
                cnt["irqs"] += 60
                line = (f"[uniq-vgpu-ml] raise_irq #{cnt['N']}: intx asserts={cnt['A']} reasserts={cnt['R']} held=0 "
                        f"suppressed=0" + (f" mapper_reasserts={cnt['M']}" if B else ""))
            f.write(line + "\n")


def reply(verb):
    global seq
    seq += 1
    if verb == "stats":
        lv, fv = rd('listeners', '0'), rd('fail_total', '0')
        both = rd('stats.both', '').split()   # R11 REWORK 031607Z: "<listeners> <fail_total>" set in ONE reply at once
        if len(both) == 2:
            lv, fv = both
        with lock:
            toks = [f"seq={seq}", "mode=standby", f"irqs={cnt['irqs']}", "irqs_dropped=0",
                    # R11 (H8): the Display1 listener count (qdev-host.c ea1ad23 l.2321 / 3188f8e l.2546); hook listeners
                    f"listeners={lv}", "attached=1",
                    f"intx_fail_total={fv}", "intx_fail_episode=0", "intx_fail_open=0",
                    "intx_fail_in_episode=0", "intx_fail_last_errno=0", "intx_fail_last_path=none",
                    "intx_fail_last_seq=0", "intx_fail_last_asserts=0", "intx_asserted=0", "intx_masked=0",
                    f"intx_trigger_index={rd('route', 'intx')}", f"intx_line_gen={rd('gen', '1')}",
                    "intx_fail_last_gen=0", "irq_msi_disabled_raises=0", "cpu_s=0.0"]
        om = rd("stats.omit", "")
        return "ok " + " ".join(t for t in toks if not (om and t.startswith(om + "=")))
    if verb == "frame":
        ff = os.path.join(ST, "frame.fail")
        if os.path.exists(ff):
            os.unlink(ff)
            return "err frame: the double's one failed read (frame.fail)"
        if rd("display", "on") == "off":
            return f"ok {seq} off"
        return f"ok {seq} 2880x1800 stride 11520 format 0x34325241"
    return f"err unknown verb {verb}"


def serve(c):
    with c:
        b = b""
        while b"\n" not in b:
            x = c.recv(4096)
            if not x:
                return
            b += x
        c.sendall((reply(b.split(b"\n")[0].decode().strip()) + "\n").encode())


threading.Thread(target=journal, daemon=True).start()
while True:
    conn, _ = LIS.accept()
    threading.Thread(target=serve, args=(conn,), daemon=True).start()
