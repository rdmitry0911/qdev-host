#!/usr/bin/python3 -I
"""r5-red-green.py - L126 R5: monitor-level cases for ruling 123856Z findings 3, 5 and 6 (the sequence-level cases
of findings 1, 2, 4 and 5 are scenarios of run-doubles-r5.sh: RED on the R4 bytes, GREEN on the R5 bytes).

RG cases run the R4 code as filed (r4/l126-mon.py 5eebdf0f imported; r4/l126-seq.sh 29a7a29c's bootok sourced) and
expect the defect (RED), then the R5 code on the same input and expect the corrected outcome (GREEN).  G cases exercise
R5 behaviour with no R4 code path (bootpass, the reviewed class list on L117's real bodies, the prior boot identities)
or confirm a non-regression.  Inputs: synthetic records, and L117's real raw disk-log bodies and W7 handoff line
(/srv/project/_l117_receipts/icons-r5f-window-20261211, read-only).  No stand, guest, systemd, network or GPU.
Usage: r5-red-green.py [R5DIR]   rc 0 = every case as expected."""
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
R5 = sys.argv[1] if len(sys.argv) > 1 else W
R4 = os.path.join(W, "r4")
L117 = "/srv/project/_l117_receipts/icons-r5f-window-20261211"
TOP = os.path.realpath(tempfile.mkdtemp(prefix="l126rg5-"))
res = []


def load(path, name):
    s = importlib.util.spec_from_file_location(name, path)
    m = importlib.util.module_from_spec(s)
    s.loader.exec_module(m)
    return m


mon4 = load(os.path.join(R4, "l126-mon.py"), "mon4")
mon5 = load(os.path.join(R5, "l126-mon.py"), "mon5")


def case(fid, name, red, red_ev, green, green_ev):
    red, green = bool(red), bool(green)
    res.append(("RG", red and green))
    print(f"{'PASS' if red and green else 'FAIL'} RG {fid} {name}\n     R4 {'RED  ' if red else 'NOT RED'}: {red_ev}\n"
          f"     R5 {'GREEN' if green else 'NOT GREEN'}: {green_ev}")


def gcase(fid, name, green, ev):
    res.append(("G", bool(green)))
    print(f"{'PASS' if green else 'FAIL'} G  {fid} {name}\n     R5 {'GREEN' if green else 'NOT GREEN'}: {ev}")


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


# ======================================================================================================= finding 3
def f3():
    """C3 eligibility: a thin burst (dN 900 < 1000, valid, exposure MEASUREMENT_HARNESS) changes the pooled verdict"""
    ad, pd = os.path.join(TOP, "f3", "arms"), os.path.join(TOP, "f3", "phase")
    os.makedirs(pd, exist_ok=True)
    for x in ("A1", "B1", "A2", "B2"):
        dc = 10 if x[0] == "A" else 13                        # idle phases: R_A 0.10, R_B 0.13 (> 1.10 x R_A)
        ph = {f"idle{i}": {"valid": True, "dN": 100, "dcpu_ticks": dc} for i in (1, 2, 3)}
        ph["burst1"] = {"valid": True, "dN": 900, "dcpu_ticks": 90, "exposure": "MEASUREMENT_HARNESS: burst dN 900 < 1000"}
        wr(os.path.join(ad, x, "score.json"), json.dumps({"stop": {"stopped": False}, "acceptance": {"c2a_violations": []},
                                                          "phases": ph}))
        wr(os.path.join(pd, f"arm-{x}.done"), "done\n")
    a = dict(ad=ad, pd=pd, seqstop=os.path.join(TOP, "f3", "L126.STOP"), panelstop=os.path.join(TOP, "f3", "PANEL.STOP"),
             out=None)
    quiet(mon4.final, ns(**a))
    r4 = mon4.rjson(os.path.join(ad, "final.json"))["c3"]
    os.remove(os.path.join(ad, "final.json"))
    quiet(mon5.final, ns(**a))
    r5 = mon5.rjson(os.path.join(ad, "final.json"))["c3"]
    case("F3", "final: a thin burst (valid, exposure not ok) is excluded from the pooled C3 sums and changes the verdict",
         r4["result"] == "PASS" and "burst1" in r4["common_phases"],
         f"R4 final: {r4['result']} over {r4['common_phases']} (R_B {r4['R_ticks_per_raise']['B1']:.4f})",
         r5["result"] == "EXCEEDED" and "burst1" not in r5["common_phases"],
         f"R5 final: {r5['result']} over {r5['common_phases']} (R_B {r5['R_ticks_per_raise']['B1']:.4f})")


# ======================================================================================================= finding 6
def lc(m, body, err, since, boot, prior=None):
    out = os.path.join(TOP, "f6", f"lc-{len(os.listdir(os.path.join(TOP, 'f6')))}.json")
    # the same namespace for both (R4 has no boot-epoch, prior-cutoff or stderr check and ignores those attributes)
    kw = dict(body=body, gnow=True, pat="Host command timeout", max=0, min=None, since=since, out=out, icase=False,
              err=err, boot_epoch=boot, prior_cutoff=prior)
    rc, _ = quiet(m.logcount, ns(**kw))
    return rc, (m.rjson(out) or {}).get("why", "") if rc else "accepted"


def f6():
    os.makedirs(os.path.join(TOP, "f6"), exist_ok=True)
    hdr = "Timestamp               Ty Process[PID:TID]\n"
    clean = wr(os.path.join(TOP, "f6", "clean.err"), "")
    boot = 1797000000
    stale = wr(os.path.join(TOP, "f6", "stale.body"), f"GNOW={boot - 50}\n{hdr}")
    r4, e4 = lc(mon4, stale, clean, boot, boot)
    r5, e5 = lc(mon5, stale, clean, boot, boot)
    case("F6", "logcount --gnow: a cutoff before the authenticated boot epoch (stale clock) is refused",
         r4 == 0, f"R4 rc {r4}: {e4}", r5 == 3 and "stale" in e5, f"R5 rc {r5}: {e5}")
    late = wr(os.path.join(TOP, "f6", "late.body"), f"GNOW={boot + 300}\n{hdr}")
    r4, e4 = lc(mon4, late, clean, boot, boot)
    r5, e5 = lc(mon5, late, clean, boot, boot, prior=boot + 400)
    case("F6", "logcount --gnow: a final cutoff not after the prior credited cutoff (tboot's) is refused",
         r4 == 0, f"R4 rc {r4}: {e4}", r5 == 3 and "prior credited cutoff" in e5, f"R5 rc {r5}: {e5}")
    warn = wr(os.path.join(TOP, "f6", "partial.err"), "log: warning: the log archive read is incomplete (partial)\n")
    hdronly = wr(os.path.join(TOP, "f6", "hdronly.body"), f"GNOW={boot + 300}\n{hdr}")
    r4, e4 = lc(mon4, hdronly, warn, boot, boot)
    r5, e5 = lc(mon5, hdronly, warn, boot, boot)
    case("F6", "logcount --gnow: a header-only read whose captured stderr reports a partial read is refused",
         r4 == 0, f"R4 rc {r4}: {e4} (R4 never reads the captured stderr)",
         r5 == 3 and "incompleteness" in e5, f"R5 rc {r5}: {e5}")
    r5, e5 = lc(mon5, hdronly, None, boot, boot)
    gcase("F6", "logcount --gnow without a captured stderr (--err) is refused", r5 == 3 and "--err" in e5, f"rc {r5}: {e5}")
    r5, e5 = lc(mon5, late, clean, boot, boot, prior=boot + 200)
    gcase("F6", "a complete read from the boot epoch to a cutoff after the prior one is credited", r5 == 0, f"rc {r5}: {e5}")


# ======================================================================================================= finding 5
def dl(m, body, hard=None):
    out = os.path.join(TOP, "f5", f"dl-{len(os.listdir(os.path.join(TOP, 'f5')))}.json")
    # R4: A1 = the unreviewed baseline arm (no --baseline); R5: --hardstop (R4 ignores it)
    kw = dict(body=body, err=None, since=1797000000, gnow_epoch=1797000600, classes_out=out + ".cls", out=out,
              baseline=None, hardstop=hard)
    rc, o = quiet(m.disklog, ns(**kw))
    return rc, o.strip().splitlines()[-1][:170] if o.strip() else ""


def real(arm):
    with open(os.path.join(L117, "stand-records/run/arms", arm, "disk.body.entries")) as f:
        t = f.read()
    return t, mon5.hashlib.sha256(t.encode()).hexdigest()


def sh(cmd, env):
    return subprocess.run(["bash", "-c", cmd], env=env, capture_output=True, text=True, timeout=60).returncode


def fn(seq, name):
    """the text of one shell function of a sequence file (stdout only; sourced by bash -c below)"""
    with open(seq) as f:
        t = f.read()
    m = re.search(rf"^{name}\(\)\{{.*?(?=^\S)", t, re.S | re.M)
    return m.group(0)


def f5():
    os.makedirs(os.path.join(TOP, "f5"), exist_ok=True)
    hdr = "Timestamp               Ty Process[PID:TID]\n"
    a1, a1sha = real("A1")
    b1, b1sha = real("B1")
    # (a) RG: an A1 compact E record with error -5 is not baseline material
    bad = wr(os.path.join(TOP, "f5", "a1-e5.body"), hdr + a1 + "2026-12-11 14:24:26.001 E  kernel[0:171] (apfs) "
             "apfs_vnop_read:880: disk3s5 read failed with error -5\n")
    r4, o4 = dl(mon4, bad)
    r5, o5 = dl(mon5, bad, "yes")
    case("F5", "A1 disk log: an unreviewed compact E record (error -5) awaits a raw-disk review instead of becoming the baseline",
         r4 == 0, f"R4 rc {r4}: {o4}", r5 == 3 and "raw-disk review" in o5, f"R5 rc {r5}: {o5}")
    # (b) G: L117's real bodies against the reviewed list
    pa = wr(os.path.join(TOP, "f5", "a1.body"), hdr + a1)
    pb = wr(os.path.join(TOP, "f5", "b1.body"), hdr + b1)
    got = {k: dl(mon5, p, h)[0] for k, p, h in (("A1/no", pa, "no"), ("A1/yes", pa, "yes"), ("B1/yes", pb, "yes"),
                                                ("B1/no", pb, "no"))}
    gcase("F5", f"reviewed class list on L117's real bodies (A1 {a1sha[:8]}, B1 {b1sha[:8]}): A1 passes either way; the "
                "B1 APFS reload class passes only after a joined hard stop",
          a1sha.startswith("6082de4c") and b1sha.startswith("9b7a8d5c") and got == {"A1/no": 0, "A1/yes": 0, "B1/yes": 0,
                                                                                   "B1/no": 3}, f"rc {got}")
    # (c) RG: bootok accepted two "ok" fragments (R4) / the ONE-line terminal only (R5)
    ad = os.path.join(TOP, "f5", "arms")
    wr(os.path.join(ad, "A1", "gstate-boot.json"), json.dumps({"ok": False, "prev": {"ok": True}}, indent=1))
    wr(os.path.join(ad, "A1", "disklog.json"), json.dumps({"ok": False, "why": "x", "sub": {"ok": True}}, indent=1))
    env = dict(os.environ, AD=ad)
    r4 = sh(fn(os.path.join(R4, "l126-seq.sh"), "bootok") + "\nbootok A1", env)
    r5 = sh(fn(os.path.join(R5, "l126-seq.sh"), "bootok") + "\nbootok A1", env)
    case("F5", "bootok: two '\"ok\": true' fragments in failed records are not a passed boot check",
         r4 == 0, f"R4 bootok rc {r4} (credited)", r5 == 1, f"R5 bootok rc {r5} (no BOOT PASS terminal)")
    # (d) G: bootpass binds the terminal to the boot, the complete join (RID-bound terminal, call epoch) and the records
    rid = "restart-20261211T150000Z-4242"
    def join(name, term=True, verdict="complete (strict=1)", hsc="no (stop record: not submitted)", call=1797000000):
        t = (f"join 2026-12-11T15:00:00Z phase=arm arm=A1 cmd=[x] rc=0\ncall epoch: {call}\nrestart: {rid}\n"
             f"stop record: [not submitted]\nhard-stop: {hsc}\nACPI request: none (no running branch)\n"
             + (f"VM 102 terminal: confirmed by the controller terminal line of {rid} [t restart: done; {rid} stop record [not submitted]]\n"
                if term else "VM 102 terminal: confirmed by the controller terminal line [t restart: done]\n")
             + f"join result: {verdict}\n")
        return wr(os.path.join(TOP, "f5", "pd", name), t)
    gs = wr(os.path.join(ad, "A2", "gstate-boot.json"), json.dumps({"ok": True, "finder_session": True, "boot": 1797000005,
                                                                     "bootuuid": "AAAAAAAA-0000-4000-8000-000000000001"}))
    dk = os.path.join(ad, "A2", "disklog.json")
    wr(dk, json.dumps({"ok": True, "new_classes": [], "hardstop_before_boot": "yes"}))
    w7 = [x for x in open(os.path.join(L117, "w7-exit.out"), errors="replace").read().splitlines()
          if x.startswith("2026-12-11T12:32:47Z") and "PENDING BOOT CHECK" in x][0]
    ss = [wr(os.path.join(TOP, "f5", f"ss{i}.txt"), w7 + "\n") for i in (1, 2)]
    prior = os.path.join(TOP, "f5", "prior.json")
    quiet(mon5.pending, ns(ss=ss, out=prior))
    pj = mon5.rjson(prior)
    gcase("F5", "pending on L117's real W7 handoff line: both RIDs and the prior boot identity (5C13A8E5) recorded",
          pj and pj["pending"] and pj["restart_ids"] == ["restart-20261211T122242Z-1115506",
                                                         "restart-20261211T123114Z-1123897"]
          and "5C13A8E5-DBB4-42BE-BF1B-E85BD8570D4F" in pj["prior_bootuuids"],
          f"pending {pj and pj['pending']} rids {pj and pj['restart_ids']} boots {pj and pj['prior_bootuuids']}")
    dkno = wr(os.path.join(ad, "A2", "disklog-no.json"), json.dumps({"ok": True, "new_classes": [],
                                                                      "hardstop_before_boot": "no"}))
    # the current stand history (coordinator 15:58Z): the 12:32:47Z W7 line, a clearing line without the parser phrases,
    # L117 R5k's real 15:45:50Z W7 handoff line (gl-arm64 STAND-STATE line 702; receipts icons-r5k w7-exit.out line 53)
    # and a coordinator line after it without the parser phrases (synthetic stand-in for line 705: its text is not in
    # the receipts): the last phrase line (702) is the pending obligation and the later line does not mask it
    r5k = open(os.path.join(os.path.dirname(L117), "icons-r5k-window-20261211", "w7-exit.out"),
               errors="replace").read().splitlines()[52]
    hist = (w7 + "\n2026-12-11T12:34:50Z coordinator: obligation-1 CLEARED (review-B1.txt); window DONE\n" + r5k
            + "\n2026-12-11T15:46:37Z coordinator: R5k window DONE; VM 102 stopped; claim released\n")
    ssk = [wr(os.path.join(TOP, "f5", f"ssk{i}.txt"), hist) for i in (1, 2)]
    pk = os.path.join(TOP, "f5", "prior-r5k.json")
    quiet(mon5.pending, ns(ss=ssk, out=pk))
    pk = mon5.rjson(pk)
    gcase("F5", "pending on the current history (W7 12:32:47Z, clearing, L117 R5k's real 15:45:50Z line, a later "
                "phrase-free coordinator line): the R5k obligation is pending, its RID and boot E7909CCD recorded",
          r5k.startswith("2026-12-11T15:45:50Z L117 icons stop handoff") and pk and pk["pending"]
          and pk["restart_ids"] == ["restart-20261211T154416Z-1230148"]
          and pk["prior_bootuuids"] == ["E7909CCD-3EDA-4B54-8958-D03CE351AC39"],
          f"pending {pk and pk['pending']} rids {pk and pk['restart_ids']} boots {pk and pk['prior_bootuuids']}")
    def bp(arm, j, hard, outname):
        out = os.path.join(ad, arm, outname)
        rc, o = quiet(mon5.bootpass, ns(arm=arm, gstate=gs, disk=dk if hard == "yes" else dkno, join=j, hardstop=hard,
                                        prior=prior, out=out))
        return rc, o.strip()[:150]
    bad = {"an INCOMPLETE join": (join("j-inc.txt", verdict="INCOMPLETE (strict=1)"), "yes"),
           "a generic terminal line without the RID": (join("j-gen.txt", term=False), "yes"),
           "a hard-stop admission the prior obligation does not support": (join("j-ok1.txt"), "no"),
           "a boot older than the joined call": (join("j-old.txt", call=1797000100), "yes")}
    for k, (j, h) in bad.items():
        rc, o = bp("A1", j, h, "bp-" + os.path.basename(j))
        gcase("F5", f"bootpass refuses {k}", rc == 3, f"rc {rc}: {o}")
    rc, o = bp("A1", join("j-ok.txt"), "yes", "boot-pass.txt")
    line = open(os.path.join(ad, "A1", "boot-pass.txt")).read() if rc == 0 else ""
    # the sequence's bootok accepts exactly that line once its named records hash as written
    wr(os.path.join(ad, "A1", "gstate-boot.json"), open(gs).read())
    wr(os.path.join(ad, "A1", "disklog.json"), open(dk).read())
    ok = sh(fn(os.path.join(R5, "l126-seq.sh"), "bootok") + f"\nbootok A1 {os.path.join(TOP, 'f5', 'pd', 'j-ok.txt')}",
            env)
    gcase("F5", "bootpass writes ONE line (boot, RID, call, join/gstate/disklog shas, prior RIDs and boots) that the "
                "sequence's bootok verifies against the same join",
          rc == 0 and line.count("\n") == 1 and "prior=restart-20261211T122242Z-1115506,restart-20261211T123114Z-1123897"
          in line and "prior_boots=5C13A8E5-DBB4-42BE-BF1B-E85BD8570D4F" in line and ok == 0,
          f"rc {rc}, bootok rc {ok}: {line[:150]}...")


f3()
f6()
f5()
n = len(res)
bad = [r for r in res if not r[1]]
print(f"SUMMARY cases={n} RG={sum(1 for r in res if r[0] == 'RG')} G={sum(1 for r in res if r[0] == 'G')} "
      f"fail={len(bad)} (temp {TOP} kept)")
sys.exit(1 if bad else 0)
