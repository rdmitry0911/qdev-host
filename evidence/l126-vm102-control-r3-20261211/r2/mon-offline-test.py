#!/usr/bin/python3
# Offline test of l126-mon.py's counter basis, scoring and argv oracle (no stand; a local child process only).
import importlib.util, json, os, subprocess, sys, tempfile, types

MOD = "/srv/project/_l126_vm104hang/vm102-control/l126-mon.py"
spec = importlib.util.spec_from_file_location("mon", MOD)
mon = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mon)
fails = 0


def check(c, msg):
    global fails
    print(("PASS " if c else "FAIL ") + msg)
    fails += not c


d = tempfile.mkdtemp(prefix="l126mon-")
a = types.SimpleNamespace(armdir=d, phase="burst1", arm="B1", pid=1, pstart=0, seq="/bin/false", since=0, seconds=0,
                          match=None, marker=os.path.join(d, "m"), watchdir=d)

# the sampled line format of qdev-host 3188f8e (A has no mapper_reasserts field)
m = mon.RAISE_RE.search("[uniq-vgpu-ml] raise_irq #600: intx asserts=510 reasserts=40 held=3 suppressed=7 mapper_reasserts=5")
check(m and m.group(1) == "600" and m.group(6) == "5", "B line parsed with mapper_reasserts")
m = mon.RAISE_RE.search("[uniq-vgpu-ml] raise_irq #60: intx asserts=51 reasserts=4 held=0 suppressed=1")
check(m and m.group(6) is None, "A line parsed without mapper_reasserts")


def phase(arm, rows, match=None):
    a.arm = arm
    a.match = match
    p = mon.Phase(a)
    for r in rows:
        p.samples.append(r)
        p.live_rate()
    return p


# rows: (t, N, A, R, H, S, M, cpu, gen)
rows = [(0, 60, 50, 4, 0, 0, 1, 100, "3"), (1, 660, 560, 44, 0, 0, 9, 160, "3")]
p = phase("B1", rows)
w, why = p.window()
check(w and w["dN"] == 600 and abs(w["rate"] - 510 / 600) < 1e-9 and w["dR"] == 40 and w["dM"] == 8,
      "C2a rate = dA/dN (reasserts not added), dR and dM separate")
check(w and abs(w["cpu_per_raise_ticks"] - 60 / 600) < 1e-9, "C3 cpu per raise from the same samples")
p = phase("B1", [(0, 60, 50, 4, 0, 0, 1, 100, "3"), (1, 600, 500, 40, 0, 0, 2, 150, "3")])
check(p.window()[0] is None and "dN" in p.window()[1], "dN < 600 is unscored")
p = phase("B1", [(0, 60, 50, 4, 0, 0, 1, 100, "3"), (1, 900, 700, 40, 0, 0, 2, 150, "4")])
check(p.window()[0] is None and "generation" in p.window()[1], "a generation change is unscored")
p = phase("B1", [(0, 60, 50, 4, 0, 0, 1, 100, "3")])
check(p.window()[0] is None, "one endpoint is unscored")
p = phase("B1", [(0, 0, 0, 0, 0, 0, 0, 0, "3"), (1, 600, 1900, 0, 0, 0, 0, 0, "3")])
check(p.stop_why and "absolute" in p.stop_why, "C2a absolute limit 3 stops B")
mj = os.path.join(d, "A1-burst1.json")
json.dump({"scored": True, "rate": 0.8}, open(mj, "w"))
p = phase("B1", [(0, 0, 0, 0, 0, 0, 0, 0, "3"), (1, 600, 800, 0, 0, 0, 0, 0, "3")], [mj])
check(p.stop_why and "relative" in p.stop_why, "C2a relative 1.5x matched A stops B (1.333 > 1.2)")
p = phase("B1", [(0, 0, 0, 0, 0, 0, 0, 0, "3"), (1, 600, 700, 0, 0, 0, 0, 0, "3")], [mj])
check(p.stop_why is None, "1.167 <= 1.2 does not stop")
json.dump({"scored": False}, open(mj, "w"))
p = phase("B1", [(0, 0, 0, 0, 0, 0, 0, 0, "3"), (1, 600, 1700, 0, 0, 0, 0, 0, "3")], [mj])
check(p.stop_why is None, "an unscored matched A gives no relative stop (absolute only: 2.83 <= 3)")
p = phase("A1", [(0, 0, 0, 0, 0, 0, None, 0, "3"), (1, 600, 1000, 0, 0, 0, None, 0, "3")], [mj])
w, _ = p.window()
check(w and w["dM"] is None and p.stop_why is None, "A: no mapper field, no relative rule")

# argv oracle: the 62 ExecStart with only the SMOKE-22 dir replaced
old = "/opt/uniq-vgpu/main-package-Z-SMOKE-22"
new = "/opt/uniq-vgpu/main-package-Q-SMOKE-28"
dr = os.path.join(d, "62.conf")
open(dr, "w").write("[Service]\n# --kms-standby in a comment\nExecStart=\nExecStart=/bin/bash -c \"sleep 20; true\" "
                    f"{old}/qdev/qdev-host device-id=0xeeee,irq=intx,display-ppi=212 --kms-standby --display-bus x --qemu-qmp y\n")
pr = subprocess.Popen(["/bin/bash", "-c", "sleep 20; true",f"{new}/qdev/qdev-host", "device-id=0xeeee,irq=intx,display-ppi=212",
                       "--kms-standby", "--display-bus", "x", "--qemu-qmp", "y"])
__import__("time").sleep(0.5)          # the child's exec completes (its cmdline is empty before)
ns = types.SimpleNamespace(dropin=dr, pkg=new, pid=pr.pid)
check(mon.argv_check(ns) == 0, "argv equal to 62 with the dir replaced")
ns.pkg = "/opt/uniq-vgpu/other"
check(mon.argv_check(ns) == 3, "argv with another package dir fails")
pr.kill()
pr2 = subprocess.Popen(["/bin/bash", "-c", "sleep 20; true",f"{new}/qdev/qdev-host", "device-id=0xeeee,irq=intx,display-ppi=212",
                        "--kms-standby", "EXTRA", "--display-bus", "x", "--qemu-qmp", "y"])
__import__("time").sleep(0.5)
ns = types.SimpleNamespace(dropin=dr, pkg=new, pid=pr2.pid)
check(mon.argv_check(ns) == 3, "an extra argv token (a non-empty expansion) fails")
pr2.kill()
print(f"SUMMARY {fails} failures")
sys.exit(1 if fails else 0)
