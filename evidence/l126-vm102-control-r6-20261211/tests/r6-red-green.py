#!/usr/bin/python3 -I
"""r6-red-green.py - L126 R6: monitor-level cases for ruling 163246Z finding 4 (the sequence-level cases of findings
1-3 are scenarios of run-doubles-r6.sh: RED on the R5 bytes, GREEN on the R6 bytes).

RG cases run the R5 code as filed (r5/l126-mon.py ae9d72a2 imported) and expect the defect (RED), then the R6 code on the
same input and expect the corrected outcome (GREEN).  G cases exercise R6 behaviour with no R5 code path (the boot
binding of bootpass and logcount, the id_sha line verified by the R6 sequence's bootok) or confirm a non-regression of
an R5 contract in the R6 input format.  Inputs: synthetic records, and L117 R5k's real 15:45:50Z W7 handoff line
(/srv/project/_l117_receipts/icons-r5k-window-20261211/w7-exit.out line 53, gl-arm64 STAND-STATE line 702; read-only).
No stand, guest, systemd, network or GPU.  Usage: r6-red-green.py [R6DIR]   rc 0 = every case as expected."""
import contextlib
import importlib.util
import io
import json
import os
import re
import subprocess
import sys
import tempfile
import types

sys.dont_write_bytecode = True
W = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
R6 = sys.argv[1] if len(sys.argv) > 1 else W
R5 = os.path.join(W, "r5")
R5K = "/srv/project/_l117_receipts/icons-r5k-window-20261211/w7-exit.out"
TOP = os.path.realpath(tempfile.mkdtemp(prefix="l126rg6-"))
res = []
HDR = "Timestamp               Ty Process[PID:TID]\n"
E79 = "E7909CCD-3EDA-4B54-8958-D03CE351AC39"
RID = "restart-20261211T154416Z-1230148"


def load(path, name):
    s = importlib.util.spec_from_file_location(name, path)
    m = importlib.util.module_from_spec(s)
    s.loader.exec_module(m)
    return m


mon5 = load(os.path.join(R5, "l126-mon.py"), "mon5")
mon6 = load(os.path.join(R6, "l126-mon.py"), "mon6")


def case(fid, name, red, red_ev, green, green_ev):
    red, green = bool(red), bool(green)
    res.append(("RG", red and green))
    print(f"{'PASS' if red and green else 'FAIL'} RG {fid} {name}\n     R5 {'RED  ' if red else 'NOT RED'}: {red_ev}\n"
          f"     R6 {'GREEN' if green else 'NOT GREEN'}: {green_ev}")


def gcase(fid, name, green, ev):
    res.append(("G", bool(green)))
    print(f"{'PASS' if green else 'FAIL'} G  {fid} {name}\n     R6 {'GREEN' if green else 'NOT GREEN'}: {ev}")


def wr(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)
    return path


def ns(**kw):
    return types.SimpleNamespace(**kw)


def quiet(fn, a):
    with contextlib.redirect_stdout(io.StringIO()) as o:
        rc = fn(a)
    return rc, o.getvalue()


def sh(cmd, env):
    return subprocess.run(["bash", "-c", cmd], env=env, capture_output=True, text=True, timeout=60).returncode


def fn(seq, name):
    """the text of one shell function of a sequence file (stdout only; sourced by bash -c below)"""
    with open(seq) as f:
        t = f.read()
    m = re.search(rf"^{name}\(\)\{{.*?(?=^\S)", t, re.S | re.M)
    return m.group(0)


def pend(m, ss, name):
    out = os.path.join(TOP, "f4", name)
    rc, _ = quiet(m.pending, ns(ss=ss, out=out))
    return rc, m.rjson(out) or {}


# ======================================================================================================= finding 4
def f4_pending():
    r5k = open(R5K, errors="replace").read().splitlines()[52]
    assert r5k.startswith("2026-12-11T15:45:50Z L117 icons stop handoff") and f"bootuuid={E79}" in r5k
    other = r5k.replace(E79, "11111111-2222-4333-8444-555555555555")
    s1 = wr(os.path.join(TOP, "f4", "ss1.txt"), r5k + "\n")
    s2 = wr(os.path.join(TOP, "f4", "ss2-other.txt"), other + "\n")
    r5, j5 = pend(mon5, [s1, s2], "p5-dis.json")
    r6, j6 = pend(mon6, [s1, s2], "p6-dis.json")
    case("F4", "pending: the two handoffs name the same RID but different pre-stop boots (the real R5k line and a copy "
               "with another boot UUID)",
         r5 == 0 and j5.get("pending"), f"R5 rc {r5}: pending {j5.get('pending')} boots {j5.get('prior_bootuuids')} "
                                        f"(taken from the first file only)",
         r6 == 3 and "disagree" in j6.get("why", ""), f"R6 rc {r6}: {j6.get('why', '')[:200]}")
    s2b = wr(os.path.join(TOP, "f4", "ss2-same.txt"), r5k + "\n")
    r6, j6 = pend(mon6, [s1, s2b], "p6-same.json")
    gcase("F4", "pending: both handoffs with the real R5k line agree (RID 154416Z, boot E7909CCD)",
          r6 == 0 and j6.get("pending") and j6.get("restart_ids") == [RID] and j6.get("prior_bootuuids") == [E79],
          f"rc {r6}: pending {j6.get('pending')} rids {j6.get('restart_ids')} boots {j6.get('prior_bootuuids')}")
    rcopy = wr(os.path.join(TOP, "f4", "ss1-copy.txt"), r5k + "\n")
    js = r5k.replace(f"bootuuid={E79}", f'"bootuuid": "{E79}"')
    s2c = wr(os.path.join(TOP, "f4", "ss2-json.txt"), js + "\n")
    r6, j6 = pend(mon6, [s1, s2c], "p6-json.json")
    gcase("F3", "pending reads a pre-stop boot in the JSON-field form (\"bootuuid\": \"X\") as the same identity",
          r6 == 0 and j6.get("prior_bootuuids") == [E79], f"rc {r6}: boots {j6.get('prior_bootuuids')}")
    return [s1, rcopy]


def lc(m, body, err, boot, idrec=None, prior=None):
    out = os.path.join(TOP, "f4", f"lc-{len(os.listdir(os.path.join(TOP, 'f4')))}.json")
    kw = dict(body=body, gnow=True, pat="Host command timeout", max=0, min=None, since=boot, out=out, icase=False,
              err=err, boot_epoch=boot, prior_cutoff=prior, idrec=idrec)
    rc, _ = quiet(m.logcount, ns(**kw))
    return rc, (m.rjson(out) or {}).get("why", "") if rc else "accepted"


def f4_logcount():
    boot, uuid = 1797000000, "AAAAAAAA-0000-4000-8000-000000000001"
    idrec = wr(os.path.join(TOP, "f4", "id.json"), json.dumps({"ok": True, "boot_uuid": uuid, "boot_epoch": boot}))
    clean = wr(os.path.join(TOP, "f4", "clean.err"), "")
    r5body = wr(os.path.join(TOP, "f4", "c4-r5.body"), f"GNOW={boot + 300}\n{HDR}")
    other = wr(os.path.join(TOP, "f4", "c4-other.body"),
               f"GNOW={boot + 300} BOOT={boot + 40} BOOTUUID=BBBBBBBB-0000-4000-8000-000000000002\n{HDR}")
    r5, e5 = lc(mon5, r5body, clean, boot)
    r6, e6 = lc(mon6, other, clean, boot, idrec)
    case("F4", "logcount --gnow: a C4 read is bound to the arm's authenticated boot (R5 credits a read that carries no "
               "boot identity; R6 refuses one that ran in another boot)",
         r5 == 0, f"R5 rc {r5}: {e5} (its payload has no boot read)",
         r6 == 3 and "not the arm's authenticated boot" in e6, f"R6 rc {r6}: {e6}")
    good = wr(os.path.join(TOP, "f4", "c4-good.body"), f"GNOW={boot + 300} BOOT={boot} BOOTUUID={uuid}\n{HDR}")
    r6, e6 = lc(mon6, good, clean, boot, idrec)
    gcase("F4", "logcount --gnow credits a complete read of the authenticated boot and records its epoch and UUID",
          r6 == 0, f"rc {r6}: {e6}")
    r6, e6 = lc(mon6, good, clean, boot, None)
    gcase("F4", "logcount --gnow without the authenticated boot record (--idrec) is refused", r6 == 3, f"rc {r6}: {e6}")
    # R5 F6 contracts in the R6 format (non-regression)
    stale = wr(os.path.join(TOP, "f4", "c4-stale.body"), f"GNOW={boot - 50} BOOT={boot} BOOTUUID={uuid}\n{HDR}")
    warn = wr(os.path.join(TOP, "f4", "partial.err"), "log: warning: the log archive read is incomplete (partial)\n")
    got = {"stale cutoff": lc(mon6, stale, clean, boot, idrec), "cutoff not after the prior": lc(mon6, good, clean, boot,
           idrec, prior=boot + 400), "partial read": lc(mon6, good, warn, boot, idrec), "no --err": lc(mon6, good, None,
                                                                                                   boot, idrec)}
    gcase("F4", "the R5 F6 refusals hold in the R6 format (stale cutoff, cutoff not after the prior, partial read, no --err)",
          all(v[0] == 3 for v in got.values()), "; ".join(f"{k}: rc {v[0]}" for k, v in got.items()))
    return idrec, boot, uuid


def f4_bootpass(ss):
    d = os.path.join(TOP, "f4", "bp")
    ad = os.path.join(d, "arms")
    rid = "restart-20261211T170000Z-4242"
    call = 1797000000
    j = wr(os.path.join(d, "pd", "join.txt"),
           f"join 2026-12-11T17:00:00Z phase=arm arm=A1 cmd=[x] rc=0\ncall epoch: {call}\nrestart: {rid}\n"
           f"stop record: [not submitted]\nhard-stop: no (stop record: not submitted)\nACPI request: none (no running branch)\n"
           f"VM 102 terminal: confirmed by the controller terminal line of {rid} [t restart: done; {rid} stop record "
           f"[not submitted]]\njoin result: complete (strict=1)\n")
    prior = os.path.join(d, "prior.json")
    quiet(mon6.pending, ns(ss=ss, out=prior))
    assert (mon6.rjson(prior) or {}).get("prior_bootuuids") == [E79]

    def recs(tag, uuid, boot, gnow, dwin, c4boot=None, c4uuid=None):
        a = os.path.join(ad, tag)
        g = wr(os.path.join(a, "gstate-boot.json"), json.dumps({"ok": True, "finder_session": True, "boot": boot,
                                                                "bootuuid": uuid, "guest_now": gnow}))
        k = wr(os.path.join(a, "disklog.json"), json.dumps({"ok": True, "new_classes": [], "hardstop_before_boot": "yes",
                                                            "window": dwin}))
        i = wr(os.path.join(a, "guest-id.json"), json.dumps({"ok": True, "boot_uuid": uuid, "boot_epoch": boot}))
        c = wr(os.path.join(a, "c4-boot.json"), json.dumps({"ok": True, "boot_epoch": c4boot or boot,
                                                            "boot_uuid": c4uuid or uuid, "since_guest_epoch": float(boot)}))
        return g, k, i, c

    def bp(m, tag, rr, arm="A1"):
        g, k, i, c = rr
        out = os.path.join(ad, tag, "boot-pass.txt")
        if os.path.exists(out):
            os.unlink(out)
        rc, o = quiet(m.bootpass, ns(arm=arm, gstate=g, disk=k, id=i, c4=c, join=j, hardstop="yes", prior=prior, out=out))
        return rc, o.strip()[:170]
    boot, gnow = call + 40, call + 400
    # (a) RG: the A1 boot repeats the inherited pre-stop boot E7909CCD
    rep = recs("rep", E79, boot, gnow, [float(boot), gnow])
    r5, o5 = bp(mon5, "rep", rep)
    r6, o6 = bp(mon6, "rep", rep)
    case("F4", "bootpass: an A1 boot equal to the inherited pre-stop boot (E7909CCD) is not the boot after the hard stop",
         r5 == 0, f"R5 rc {r5}: {o5}", r6 == 3, f"R6 rc {r6}: {o6}")
    # (b) RG: a disk-log window from a different boot (its epoch 1000 s before this boot's)
    mis = recs("mis", "AAAAAAAA-0000-4000-8000-000000000001", boot, gnow, [float(boot - 1000), gnow])
    r5, o5 = bp(mon5, "mis", mis)
    r6, o6 = bp(mon6, "mis", mis)
    case("F4", "bootpass: a disk-log window that does not start at the authenticated boot epoch (another boot's interval)",
         r5 == 0, f"R5 rc {r5}: {o5}", r6 == 3 and "disk-log window" in o6, f"R6 rc {r6}: {o6}")
    # G: the other bindings
    end = recs("end", "AAAAAAAA-0000-4000-8000-000000000001", boot, gnow, [float(boot), gnow - 100])
    rc, o = bp(mon6, "end", end)
    gcase("F4", "bootpass refuses a disk-log window that does not end at the console record's guest clock", rc == 3, f"rc {rc}: {o}")
    cg = recs("cg", "AAAAAAAA-0000-4000-8000-000000000001", boot, gnow, [float(boot), gnow])
    g = json.load(open(cg[0]))
    g["bootuuid"] = "CCCCCCCC-0000-4000-8000-000000000003"
    wr(cg[0], json.dumps(g))
    rc, o = bp(mon6, "cg", cg)
    gcase("F4", "bootpass refuses a console record of another boot than the authenticated one", rc == 3 and "console" in o,
          f"rc {rc}: {o}")
    c4x = recs("c4x", "AAAAAAAA-0000-4000-8000-000000000001", boot, gnow, [float(boot), gnow],
               c4uuid="DDDDDDDD-0000-4000-8000-000000000004")
    rc, o = bp(mon6, "c4x", c4x)
    gcase("F4", "bootpass refuses a boot-wide C4 record of another boot", rc == 3 and "C4" in o, f"rc {rc}: {o}")
    # G: the positive line (id_sha) and the R6 sequence's bootok over it
    okr = recs("A1", "AAAAAAAA-0000-4000-8000-000000000001", boot, gnow, [float(boot), gnow])
    rc, o = bp(mon6, "A1", okr)
    line = open(os.path.join(ad, "A1", "boot-pass.txt")).read() if rc == 0 else ""
    env = dict(os.environ, AD=ad)
    ok = sh(fn(os.path.join(R6, "l126-seq.sh"), "bootok") + f"\nbootok A1 {j}", env)
    gcase("F4", "bootpass writes ONE line with id_sha and the inherited RID/boot; the R6 sequence's bootok verifies it",
          rc == 0 and line.count("\n") == 1 and re.search(r" id_sha=[0-9a-f]{64} ", line) and f"prior={RID}" in line
          and f"prior_boots={E79}" in line and ok == 0, f"rc {rc}, bootok rc {ok}: {line[:150]}...")


os.makedirs(os.path.join(TOP, "f4"), exist_ok=True)
ssr = f4_pending()
f4_logcount()
f4_bootpass(ssr)
n = len(res)
bad = [r for r in res if not r[1]]
print(f"SUMMARY cases={n} RG={sum(1 for r in res if r[0] == 'RG')} G={sum(1 for r in res if r[0] == 'G')} "
      f"fail={len(bad)} (temp {TOP} kept)")
sys.exit(1 if bad else 0)
