#!/bin/bash
# run-doubles-r11c.sh - L126 R11c (addendum 5): run-doubles-r11.sh (07a5b45c) with the doubles tree r11c/tests/doubles-r11
# (= tests/doubles-r11 plus race-hook.sh) and the R11c scenarios: cfgrewrite / cfgchange ((a) the cfg refs by content),
# invrace1 / invrace2 / invother / invreinv / invstate / invinv ((b) the procinv mid-exit race: one bounded re-check).
# RED = SEQF/MONF=r11b/... EXPECT=red on the dchk cases.  (c1) PH_SLEEP is a host constant the harness replaces (its
# PH_SLEEP=3): checked by the seq diff, not here.  Everything below is R11's.
# run-doubles-r11.sh - L126 R11 offline harness (derived from run-doubles-r10.sh; the doubles tree tests/doubles-r11).
# R11 scenarios: haltclean (A1, B1, exit with a guest that halts when asked and the stand's expiring ACPI request),
# haltfb (no stop within HALT_S: FALLBACK, R9's path), haltboot (another boot: STOP), haltnopw (no guest.pw: arm STOP,
# exit FALLBACK), haltleave (102-gpu0r survives: STOP), haltkey (another host key: STOP).  Doubles changed for R11: the
# ssh double's halt call (password on stdin only, boot compare, scheduled stop) and its model of `log show`'s own
# invocation record (C4); journalctl without _PID (journal-system.txt); the controller double's `halted`.  The
# harness places a secret guest.pw (0600) and checks it reaches the guest double on stdin only.  RED = SEQF/MONF=r10/...
# GFIX=r10 EXPECT=red on the R11 scenarios.  SEQF for R11: r11w/l126-seq.sh until staged.
# Consultation scenarios (coordinator decisions on CONSULT-R11-HARNESS-20261211.md): haltearly (exit-mode halt after an
# early STOP), haltbadpw (a refused sudo: immediate FALLBACK), haltcut (a reply cut before its END line), c4self (the
# log tool's own record), resleep (H3: a display that re-sleeps after each wake; gx uwake keeps the ON gates; cycle 0's
# watch records it), listeners (H8), rtboot (H9).  Doubles changed: the ssh double's wrong-password and halt.cut
# hooks, tag bases sleep0/wake0/uwake*, display.resleep_s; guest fixtures pred (the IOSurfaceRoot kernel line), rt
# (@BOOTUUID@), drv (+ dev.uniqvgpu.armgl, + org.applevirgl.VmmHideAnisette), guest-r5/tools (26), uwake; guest-r10
# (R10's fixtures, for RED); the ssh double's log.noself (RED only).  Cycle 0 (P0): c0nojournal / c0nowake (a STOP at
# cycle 0's gates); the R8 regression checks moved by cycle 0: bootsleep (the STOP at c0-pre-frame), nojournal /
# nowakeedge (the stand-in's off@2 / on@2: cycle 1's gate), repeatasleep (three off/on pairs).
# R11 REWORK 031607Z: listenersfail (one post-ready reply with intx_fail_total=1 AND listeners=1, the stand-in's atomic
# stats.both hook: the panel STOP path, the C2a error kept in the reason).
# R11 REWORK 020817Z: listeners (F1: the viewer attaches after readiness; the durable PANEL.STOP path: exit refuses, the
# claim stays held, nothing submitted), rtboot (F2: positive cycle-0 evidence on the same host processes, another
# guest boot: STOP at gx rt 0 before any measured action or mark), rtboot1 (H9 at wake 1; the ssh double's per-call
# fixture guest/at.<tag>).
# (R10 header:)
# run-doubles-r10.sh - L126 R10 offline harness (the C1 route marker; derived from run-doubles-r9.sh, everything else
# unchanged).  R10 scenarios: c1silent (the R9 window's A1 journal shape: init + raise lines, no route line), c1noraise
# (no raise_irq line), c1init (no init line / the auto-mode init line).  Doubles changed for R10: the stand-in writes
# the plugin's intx_init line first; hooks init.silent, init.mode, route.silent.  RED = SEQF/MONF=r9/... EXPECT=red on
# the R10 scenarios.
# (R9 header:)
# run-doubles-r9.sh - L126 R9 offline harness (ruling 202703Z findings 1-3; derived from run-doubles-r8.sh: the R4-R8
# regression set kept, adapted only where R9 changed a contract: green also asserts each cycle's four sleep/wake
# receipts in score.json (F3), the lockstate record in guest-dset.json (F2) and no relative comparison left unresolved
# at MON.END (F1)).  R9 scenarios: endframe (F1: one failed display read at burst1's end mark), dset9 = klock,
# crossed (Codex 203149Z body 1) and spaceuser (body 2; R8 also refuses it: a check in both runs).  Doubles changed
# for R9: awk = mawk (the stand's awk, first in PATH), the stand-in's frame.fail hook, guest/dset and guest-dset/*
# carry the root's "IOConsoleLocked" line (the R9 reader prints it), new guest-dset/klock, crossed, spaceuser.
# RED = SEQF/MONF=r8/... EXPECT=red on the R9 scenarios (endframe dset9).
# (R8 header:)
# run-doubles-r8.sh - L126 R8 offline harness (the addendum to ALLOW 185927Z: fold-ins (a)-(d); derived from
# run-doubles-r7.sh: the R4-R7 regression set kept, adapted only where R8 changed a contract: green has no sleep capture
# branch (both arms: endpoint OFF + journal edge; wake: ON + capture + journal edge, no cmp); samecap now expects the
# sleep-capture STOP; R7's dwake is gone (display checks only, on the owner's settings); bootsleep now expects the
# STOP before the burst).  R8 scenarios: sleepshot, nojournal, nowakeedge, repeatasleep, dset (sleep10, idlenone,
# locked).  Doubles changed for R8: the guest fixture guest/dset (the owner's settings in effect: a synthetic body in
# the output shape of L117 R5n's SETREAD, parsed like its lockstate(); no live sample yet) and its variants
# guest-dset/*; the stand-in's display.nojournal and display.repeat hooks.  RED = SEQF/MONF=r7/... EXPECT=red on the
# R8 scenarios.
# (R7 header:)
# run-doubles-r7.sh - L126 R7 offline harness (ruling 174006Z findings 1-2; derived from run-doubles-r6.sh: the R4-R6
# regression set kept, adapted only where R7 changed a contract (the checked disposition wording; the UNKNOWN refusal
# text), plus the R7 scenarios owntriglog and pendunrid).  GFIX default r6 (unchanged guest fixtures).  Doubles changed
# for R7: the watcher double's real order (TRIGGER log line before trigger.txt, TRIGGERED opened before written,
# "snapshot done in" last) and the window hooks watch.logonly_s / watch.termgap_s.  RED = SEQF/MONF=r6/... EXPECT=red.
# (R6 header:)
# run-doubles-r6.sh - L126 R6 offline harness (ruling 163246Z findings 1-4; derived from run-doubles-r5.sh: the R4/R5
# regression set kept, adapted only where R6 changed a contract, plus the R6 scenarios).  R6 parameters: GFIX = r6
# (default: guest-r4, guest-r5, then guest-r6 overlaid: tboot/tfinal read the boot epoch and UUID) | r5 (the RED run on
# the R5 bytes).  Doubles changed for R6 (fidelity or opt-in hooks only): the watcher double has intx-watch.py's
# SIGTERM/SIGINT handlers and writes the harness marker watch.fired; systemctl stop sends SIGCONT after SIGTERM
# (systemd.kill(5)); systemctl show of an owned watcher with owntrig.arm fires the watcher first; qm delay1.qm.<verb>
# (one-shot) and hook.qm; the controller double hook.ctl.  RED = SEQF/MONF=r5/... GFIX=r5 EXPECT=red.
# (R5 header:)
# run-doubles-r5.sh - L126 R5 offline harness for l126-seq.sh + l126-mon.py (ruling 123856Z findings 1-6; derived from
# run-doubles-r4.sh: the R4 regression set kept, adapted only where R5 changed a contract, plus the R5 scenarios).
# R5 parameters: GFIX = r5 (default: guest-r4 then guest-r5 overlaid: the tools set with perl, L117's real A1 disk-log
# body) | r4; MONX = the monitor's extra options (default "--poll-s 0.5"; the R4 monitor run adds --guest-every-s 2).
# RED = the R4 bytes (r4/) with GFIX=r4 and EXPECT=red; GREEN = the R5 bytes with the defaults.
# Off-stand, CT119-safe: no GPU, no VM, no systemd, no network.  The sequence copy substitutes ONLY the block between
# its "host constants" markers (temp paths, the doubles' digests, short phases and caps); everything else runs as filed.
# The monitor runs as filed.  Doubles (tests/doubles): the controller (l125-stand.sh 086b140a interface and output
# shapes, incl. the per-restart evidence dir and stop record), systemctl (loaded drop-in snapshot), systemd-run, qm,
# pvesm, journalctl, ssh, ssh-keyscan, ip, ping, dpkg-query, intx-watch; stand-ins (compiled here) for the qdev-host and
# QEMU processes; real: bash, coreutils, socat, flock, setsid, ssh-keygen, qemu-img (temp images only), python3.
# Fixtures from AppleVirgl main 36e3bb49fa (the L125 host snapshot of 2026-12-09: 62 dropin, 102.conf, 102/104 env) are
# read with git show; VM 102's command line follows the L117 scope-C capture R5E (2026-12-11T10:55Z): -blockdev JSON
# drives (pflash0, drive-efidisk0, drive-virtio0), args drives under the VM's image dir, the tb (device) and mem
# (memfd object) readconfigs, the hookscript chain.  NONE of this is stand, guest or GPU evidence.
# Parameters (env): SEQF / MONF = the sequence / monitor under test (default: the R4 files); GFIX = r4 (default: the
# R4 guest fixtures overlaid) | r3; SHAPE = blockdev (default, the real VM 102 shape) | drive (R3's harness shape);
# EXPECT = green (default) | red: a `dchk` check asserts the corrected behaviour (green) or the R3 defect (red).
# Usage: run-doubles-r4.sh [SCENARIO...]   (default: the regression set + the R4 scenarios).  Output: PASS/FAIL lines.
set -u
W=$(cd "$(dirname "$0")/.." && pwd); D=$W/tests/doubles-r11
AV=/srv/project/apple-virgl; AVREV=36e3bb49fa; FX=evidence/runs/l125-hdmi-display1-stand/tests/fixtures-host-20261209-qsm/root
TOP=$(realpath "$(mktemp -d "${TMPDIR:-/tmp}/l126r11.XXXXXX")"); echo "TEMP $TOP"
SEQF=${SEQF:-$W/l126-seq.sh}; MONF=${MONF:-$W/l126-mon.py}; GFIX=${GFIX:-r6}; SHAPE=${SHAPE:-blockdev}; EXPECT=${EXPECT:-green}
MONX=${MONX:---poll-s 0.5}
ER=950; TR=90   # the harness EXIT_RESERVE_S and TRIAGE_RESERVE_S (R5: the exit plan with 10 s caps sums to 900, triage 80)
echo "UNDER TEST: seq $(sha256sum < "$SEQF" | cut -c1-16) mon $(sha256sum < "$MONF" | cut -c1-16) GFIX=$GFIX SHAPE=$SHAPE EXPECT=$EXPECT"
pass=0; fail=0; KILL=()
ok(){ pass=$((pass+1)); echo "PASS $1"; }
no(){ fail=$((fail+1)); echo "FAIL $1"; }
# R7: a check runs in a subshell (an `exit 1` inside a check's loop fails the check, it no longer ends the harness)
chk(){ if ( eval "$2" ); then ok "$1"; else no "$1   [$2]"; fi; }
# dchk: a defect check; green: the condition (the corrected behaviour) must hold; red: it must NOT hold (R3's defect)
dchk(){ if [ "$EXPECT" = red ]; then if ( eval "$2" ); then no "RED $1 (the R3 bytes do not show the defect)   [$2]"; else ok "RED $1"; fi
        else chk "GREEN $1" "$2"; fi; }
sha(){ sha256sum < "$1" | cut -c1-64; }
PKGN_A=main-package-UNIQVGPU-ARM64-qdevea1ad23-qmetal971c11d5b-air5979063-avfa4c6236e-bridge3BA662C3-SMOKE-28
PKGN_B=main-package-UNIQVGPU-ARM64-qdev3188f8e-qmetal4bb0eab1f-airf10ea3a-av64b27456b-bridge3BA662C3-SMOKE-28
mkdir -p "$TOP/build" "$TOP/fix"
cc -O0 -DTAG='"A"' -o "$TOP/build/qdev-host-A" "$D/qdevhost-standin.c" && cc -O0 -DTAG='"B"' -o "$TOP/build/qdev-host-B" "$D/qdevhost-standin.c" \
  && cc -O0 -o "$TOP/build/qemu-system-aarch64" "$D/qemu-standin.c" || { echo "BUILD FAILED"; exit 2; }
for f in etc/systemd/system/qdev-host-device@102-gpu0r.service.d/62-l125-vm102-smoke22.conf etc/pve/qemu-server/102.conf \
         etc/qdev-host/units/102-gpu0r.env etc/qdev-host/units/104-gpu0r.env; do
  git -C "$AV" show "$AVREV:$FX/$f" > "$TOP/fix/${f##*/}" || { echo "FIXTURE $f FAILED"; exit 2; }; done

# ---------------------------------------------------------------------------------------------------- one temp stand
showcmd(){ # the QEMU command line of the fixture VM 102 in $SHAPE
  local Z=$T/zvol/rpool/data I=$T/images/102 Q=$T/qemu/qemu-system-aarch64 FW=$T/fw/AAVMF_CODE.fd V1=${1:-}
  [ -n "$V1" ] || V1=$Z/vm-102-disk-1
  if [ "$SHAPE" = blockdev ]; then
    printf '%s' "$Q -id 102 -name macos-kctest -no-shutdown -blockdev '{\"driver\":\"raw\",\"file\":{\"driver\":\"file\",\"filename\":\"$FW\"},\"node-name\":\"pflash0\",\"read-only\":true}'"
    printf '%s' " -blockdev '{\"detect-zeroes\":\"on\",\"discard\":\"ignore\",\"driver\":\"throttle\",\"file\":{\"driver\":\"raw\",\"file\":{\"driver\":\"host_device\",\"filename\":\"$Z/vm-102-disk-0\",\"node-name\":\"ed7b\",\"read-only\":false},\"node-name\":\"fd7b\",\"read-only\":false,\"size\":65536},\"node-name\":\"drive-efidisk0\",\"read-only\":false,\"throttle-group\":\"throttle-drive-efidisk0\"}'"
    printf '%s' " -blockdev '{\"detect-zeroes\":\"unmap\",\"discard\":\"unmap\",\"driver\":\"throttle\",\"file\":{\"driver\":\"qcow2\",\"file\":{\"driver\":\"file\",\"filename\":\"$V1\",\"node-name\":\"e019\",\"read-only\":false},\"node-name\":\"f019\",\"read-only\":false},\"node-name\":\"drive-virtio0\",\"read-only\":false,\"throttle-group\":\"throttle-drive-virtio0\"}'"
    printf '%s' " -device 'virtio-blk-pci,drive=drive-virtio0,id=virtio0,bus=pcie.0,addr=0xa,bootindex=100,write-cache=on' -machine 'pflash0=pflash0,pflash1=drive-efidisk0,type=virt+pve0'"
  else
    printf '%s' "$Q -id 102 -name 'macos-kctest,debug-threads=on' -machine 'type=virt,gic-version=3' -drive 'if=pflash,unit=0,format=raw,readonly=on,file=$FW' -drive 'if=pflash,unit=1,id=drive-efidisk0,format=raw,file=$Z/vm-102-disk-0'"
    printf '%s' " -drive 'file=$V1,if=none,id=drive-virtio0,format=qcow2'"
  fi
  printf '%s\n' " -readconfig $T/cfg/tb/102.cfg -device '{\"driver\":\"vfio-user-pci\",\"id\":\"gpu0r\",\"bus\":\"pcie.0\",\"addr\":\"0x2\",\"rombar\":0}' -drive 'if=none,id=osxpve-esp,format=raw,file=$I/vm-102-esp.raw' -drive 'if=none,id=osxpve-aux,format=raw,file=$I/vm-102-aux.raw' -readconfig $T/cfg/mem/102.cfg -machine memory-backend=qdev-mem"; }
setup(){ # NAME: a fresh stand under $TOP/NAME; exports the doubles' environment
  N=$1; T=$TOP/$N; mkdir -p "$T"; S=$T/st; K=$T/K
  mkdir -p "$K/bin" "$S/units" "$S/guest" "$T/lane" "$T/uvg" "$T/etc/dd102" "$T/etc/dd104" "$T/run/102-gpu0r" "$T/opt" "$T/in" \
           "$T/keys" "$T/root/usr/local/bin" "$T/watch" "$T/bin" "$T/fw" "$T/disk" "$T/cfg/tb" "$T/cfg/mem" "$T/qemu" "$T/path" \
           "$T/zvol/rpool/data" "$T/images/102" "$T/snippets" "$T/sbin" "$T/etc/qdev-host/vms" "$T/alt"
  for X in A B; do eval "P=\$T/opt/\$PKGN_$X"; mkdir -p "$P/qdev/plugins" "$P/qdev/units" "$P/lib"
    cp "$TOP/build/qdev-host-$X" "$P/qdev/qdev-host"; echo "plugin $X" > "$P/qdev/plugins/uniq-vgpu.so"; echo "libmlapi $X" > "$P/lib/libmlapi.so"
    echo "disp $X" > "$P/qdev/qdev-disp"; echo "template" > "$P/qdev/units/qdev-host-disp@.service"
    printf 'qdev-panelctl SMOKE-28 %s\nwaiting: \ncannot be probed\n' "$X" > "$P/qdev/qdev-panelctl"; echo "tar $X" > "$T/in/$(eval echo \$PKGN_$X).tar.zst"; done
  printf 'qdev-panelctl SMOKE-20 (S0 client)\n' > "$T/bin/qdev-panelctl"; cp "$T/bin/qdev-panelctl" "$T/root/usr/local/bin/qdev-panelctl"
  printf '#!/bin/bash\n# restart-102.sh: talks to control.sock\n' > "$T/uvg/restart-102.sh"
  sed -e "s#/run/qdev-host/102-gpu0r/control.sock#$T/run/102-gpu0r/control.sock#g" "$TOP/fix/62-l125-vm102-smoke22.conf" > "$T/etc/dd102/62-l125-vm102-smoke22.conf"
  cp "$TOP/fix/102-gpu0r.env" "$T/etc/102-gpu0r.env"; cp "$TOP/fix/104-gpu0r.env" "$T/etc/104-gpu0r.env"
  # 102.conf with its args paths moved under the temp stand (images dir, readconfigs); qm config serves the same text
  sed -e "s#/var/lib/vz/images/102/#$T/images/102/#g" -e "s#/var/lib/qdev-host/tb/102.cfg#$T/cfg/tb/102.cfg#" \
      -e "s#/var/lib/qdev-host/mem/102.cfg#$T/cfg/mem/102.cfg#" "$TOP/fix/102.conf" > "$T/etc/102.conf"
  cp "$T/etc/102.conf" "$S/102.conf"; echo 104 > "$T/run/display-owner"; echo released > "$T/lane/lock.state"
  printf '2026-12-11T09:00:00Z harness: the lane stand handoff\n' > "$T/lane/STAND-STATE.txt"
  printf '2026-12-11T09:00:00Z harness: the uvg stand handoff\n' > "$T/uvg/STAND-STATE.txt"
  ssh-keygen -q -t ed25519 -N '' -C '' -f "$T/keys/hk"; cut -d' ' -f1,2 "$T/keys/hk.pub" > "$S/hostkey.line"; echo gkey > "$T/keys/gkey"
  # R11: the coordinator-placed guest.pw (a harness secret, 0600) and the value the guest double expects on stdin
  PWSECRET="harness-secret-$N-$$"; (umask 077; printf '%s\n' "$PWSECRET" > "$K/guest.pw"); printf '%s' "$PWSECRET" > "$S/pw.expect"
  FP=$(ssh-keygen -l -f "$T/keys/hk.pub" | awk '{print $2}'); HK=$(cut -d' ' -f2 "$T/keys/hk.pub")
  echo bc:24:11:a1:6b:02 > "$S/guest.mac"; echo bc:24:11:a1:6b:02 > "$S/neigh.mac"; cp "$D"/guest/* "$S/guest/"
  case $GFIX in r4|r5|r6|r10) cp "$D"/guest-r4/* "$S/guest/";; esac; case $GFIX in r5|r6|r10) cp "$D"/guest-r5/* "$S/guest/";; esac
  case $GFIX in r6|r10) cp "$D"/guest-r6/* "$S/guest/";; esac
  # R11: GFIX=r10 (the RED run on the R10 bytes) = r6 + R10's drv/pred/tools/rt fixtures (guest-r10: copies of tests/doubles'),
  # so that the R10 bytes reach the R11 scenarios' steps instead of stopping at R11's new fixture shapes
  [ "$GFIX" = r10 ] && cp "$D"/guest-r10/* "$S/guest/"
  # R11 RED: the ssh double returns no self record (log.noself) so the R10 bytes pass C4 and reach each scenario's step;
  # c4self keeps the record (its RED is the C4 STOP itself)
  if [ "$GFIX" = r10 ] && [ "$N" != c4self ]; then touch "$S/log.noself"; fi
  cp "$TOP/build/qemu-system-aarch64" "$T/qemu/"; head -c 65536 /dev/urandom > "$T/fw/AAVMF_CODE.fd"
  head -c 65536 /dev/zero > "$T/zvol/rpool/data/vm-102-disk-0"; head -c 1048576 /dev/zero > "$T/disk/base.raw"
  head -c 65536 /dev/zero > "$T/images/102/vm-102-esp.raw"; head -c 65536 /dev/zero > "$T/images/102/vm-102-aux.raw"
  head -c 65536 /dev/zero > "$T/zvol/rpool/data/vm-103-disk-1"
  qemu-img create -q -f qcow2 -b "$T/disk/base.raw" -F raw "$T/zvol/rpool/data/vm-102-disk-1" || no "$N: qemu-img create"
  qemu-img create -q -f qcow2 -b "$T/disk/base.raw" -F raw "$T/alt/vm-102-disk-1" || no "$N: qemu-img create alt"
  printf '[device "qdev-tb0"]\n  driver = "pcie-root-port"\n  bus = "pcie.0"\n  chassis = "20"\n  addr = "0x14"\n' > "$T/cfg/tb/102.cfg"
  printf '[object "qdev-mem"]\n  qom-type = "memory-backend-memfd"\n  size = "8G"\n  share = "on"\n' > "$T/cfg/mem/102.cfg"
  printf '#!/usr/bin/perl\n# qdev-host hookscript (double)\nexec "/usr/sbin/qdevctl", "hook", @ARGV;\n' > "$T/snippets/qdev-host-hook.pl"
  printf '#!/bin/sh\n# qdevctl (double)\n' > "$T/sbin/qdevctl"; printf '{"previous_hookscript": null, "vmid": 102}\n' > "$T/etc/qdev-host/vms/102.json"
  showcmd > "$S/showcmd.txt"
  for x in systemctl systemd-run qm pvesm journalctl ssh ssh-keyscan ip ping dpkg-query comm awk; do cp "$D/$x" "$T/path/$x"; chmod +x "$T/path/$x"; done
  cp "$D/ctl-double.sh" "$K/bin/l125-stand.sh"; cp "$D/inv-double.py" "$K/bin/l125-procinv.py"; cp "$MONF" "$K/bin/l126-mon.py"
  cp "$D/watch-double.py" "$T/watch/intx-watch.py"; chmod +x "$K/bin/l125-stand.sh" "$T/watch/intx-watch.py"
  PA=$T/opt/$PKGN_A; PB=$T/opt/$PKGN_B
  { echo "K=$K"; echo "CTL_SHA=$(sha "$K/bin/l125-stand.sh")"; echo "INV_SHA=$(sha "$K/bin/l125-procinv.py")"; echo "MON_SHA=$(sha "$K/bin/l126-mon.py")"
    echo "WATCH=$T/watch/intx-watch.py"; echo "WATCH_SHA=$(sha "$T/watch/intx-watch.py")"
    echo "LANED=$T/lane; UST=$T/uvg/STAND-STATE.txt; FLOCKF=$T/uvg/.stand-102.lock"
    echo "DD=$T/etc/dd102; DD104=$T/etc/dd104"
    echo "ENV102=$T/etc/102-gpu0r.env; ENV104=$T/etc/104-gpu0r.env; CONF102=$T/etc/102.conf"
    echo "SEATCONF=$T/etc/seat.conf; PANELCTL=$T/bin/qdev-panelctl; OWNERF=$T/run/display-owner"
    echo "C102=$T/run/102-gpu0r/control.sock; QSERIAL=$T/run/102.serial0"
    echo "OPT=$T/opt; TARDA=$T/in; TARDB=$T/in"
    echo "GKEY=$T/keys/gkey; GIP=10.99.0.131; GUSER=dima; GBR=vmbr1"
    echo "WINDOW_S=${C_WINDOW_S:-9600}; ARM_NEED_S=10; EXIT_RESERVE_S=$ER; TRIAGE_RESERVE_S=$TR; RESTART_MIN_S=5; EXIT_RESTART_S=700; EXIT_RESTART_MIN_S=5"
    # R5: every cap covers the sequence's KG (6 s) teardown reserve (a cap < KG+2 is refused by R5's runstep)
    echo "XC_OWN=10; XC_SHOW=10; XC_STATE=10; XC_PRE=10; XC_KILL=10; XC_PUB=10; XC_TERM=10; XC_INV=10; XC_MF=10; XC_RB=10"
    echo "XC_RELOAD=10; XC_UNIT=10; XC_PIN=10; XC_CHECK=10; XC_REL=10; XC_REC=10"
    echo "HALT_S=${C_HALT_S:-5}; HSETTLE_S=5; XC_HALT=40; PWOWNER=$(id -un)"     # R11: the halt's bounds, short
    echo "TC_MON=10; TC_SNAP=10; TC_OWN=10; TC_PUB=10; TC_JC=10; TC_SHOW=10; TC_INV=10; TC_STATE=10"
    echo "RC_TB=$T/cfg/tb/102.cfg=$(sha "$T/cfg/tb/102.cfg"); RC_MEM=$T/cfg/mem/102.cfg"
    echo "PRIOR_CLEARED=\"restart-20261211T100000Z-1 cleared by the harness clearing line\""
    echo "PH_BURST=4; PH_IDLE=3; PH_SLEEP=3; PH_POST=3; SETTLE_S=1; SLEEP_WAIT_S=1; WAKE_WAIT_S=1; BURST_S=1; READY_S=20"
    echo "C0_GAP_S=1; C0_WATCH_S=${C_C0_WATCH_S:-2}"     # R11 cycle 0, short
    echo "RT_MAX_MS=${C_RT_MAX_MS:-10000}; INTID_EXP=37"
    echo "VMDIR=$T/images/102; VMJSON=$T/etc/qdev-host/vms/102.json; QDEVCTL=$T/sbin/qdevctl; HOOK_VOL=local:snippets/qdev-host-hook.pl"
    echo "HOOK_SHA=$(sha "$T/snippets/qdev-host-hook.pl"); QDEVCTL_SHA=$(sha "$T/sbin/qdevctl")"
    echo "FIND_ROOT=$T/root; CALLER_DIRS=\"$T/root/usr/local/bin $T/root/absent\"; CALLER_GLOB=\"$T/uvg/*.sh\""
    echo "MON_X=\"$MONX\""
    echo "PKGN_A=$PKGN_A"; echo "PKGN_B=$PKGN_B"
    echo "TAR_A=\$TARDA/\$PKGN_A.tar.zst; SHA_A=$(sha "$T/in/$PKGN_A.tar.zst")"; echo "TAR_B=\$TARDB/\$PKGN_B.tar.zst; SHA_B=$(sha "$T/in/$PKGN_B.tar.zst")"
    echo "P_A=\$OPT/\$PKGN_A; P_B=\$OPT/\$PKGN_B"; echo "TMPL=$(sha "$PA/qdev/units/qdev-host-disp@.service")"
    echo "QDEV_A=$(sha "$PA/qdev/qdev-host"); QDEV_B=$(sha "$PB/qdev/qdev-host")"; echo "CLIENT28=$(sha "$PA/qdev/qdev-panelctl")"
    echo "MEM_A=\"qdev/qdev-host=\$QDEV_A\""; echo "MEM_B=\"qdev/qdev-host=\$QDEV_B\""; } > "$T/consts.sh"
  awk -v cf="$T/consts.sh" '/^# ==== host constants/{print; while((getline l < cf) > 0) print l; skip=1; next} /^# ==== end host constants/{skip=0} !skip{print}' \
    "$SEQF" > "$K/bin/l126-seq.sh"; chmod +x "$K/bin/l126-seq.sh"
  { echo "DROPIN62_S0=$(sha "$T/etc/dd102/62-l125-vm102-smoke22.conf")"; echo "ENV102_S0=$(sha "$T/etc/102-gpu0r.env")"; echo "CONF102_S0=$(sha "$T/etc/102.conf")"; echo "RCMEM_S0=$(sha "$T/cfg/mem/102.cfg")"
    echo "CLIENT_S0=$(sha "$T/bin/qdev-panelctl")"; echo "S0_OC=owner-check"; echo "S0_OD=owner-detail"; echo "GUEST_FP=$FP"; echo "GUEST_HOSTKEY=$HK"; echo "GUEST_BUILD=25C56"; } > "$K/params"
  export PATH="$T/path:$ORIGPATH" DBL_ST=$S DBL_K=$K DBL_LANED=$T/lane DBL_OWNERF=$T/run/display-owner DBL_C102=$T/run/102-gpu0r/control.sock \
    DBL_DD=$T/etc/dd102 DBL_SEATCONF=$T/etc/seat.conf DBL_SERVER=$D/standin-server.py DBL_QSERIAL=$T/run/102.serial0 DBL_HB_S=1 \
    DBL_ZVOL=$T/zvol/rpool/data DBL_SNIP=$T/snippets
  [ "$(command -v systemd-run)" = "$T/path/systemd-run" ] && [ "$(command -v systemctl)" = "$T/path/systemctl" ] && [ "$(command -v ssh)" = "$T/path/ssh" ] \
    && [ "$(command -v journalctl)" = "$T/path/journalctl" ] && [ "$(command -v qm)" = "$T/path/qm" ] && [ "$(command -v pvesm)" = "$T/path/pvesm" ] \
    && [ "$(command -v awk)" = "$T/path/awk" ] && awk -W version 2>&1 | head -n 1 | grep -q '^mawk 1\.3\.4' \
    || { echo "ABORT: a double is not first in PATH"; exit 2; }
  systemctl daemon-reload                         # the double's loaded drop-in snapshot = the S0 drop-in dir
  SEQ=$K/bin/l126-seq.sh; }
ORIGPATH=$PATH
run(){ # PHASE [ARG]: the sequence copy, bounded; output in $T/out-PHASE[-ARG].txt; sets RC and EL (seconds)
  local o="$T/out-$1${2:+-$2}.txt" t0; t0=$(date +%s.%N); T0RUN=${t0%.*}
  timeout -k 5 300 bash "$SEQ" "$@" > "$o" 2>&1; RC=$?; EL=$(echo "$(date +%s.%N) - $t0" | bc); TEND=$(date +%s)
  echo "  [$N] $* -> rc $RC in ${EL%.*} s"; [ "${VERBOSE:-0}" = 1 ] && tail -n 5 "$o" | sed 's/^/    | /'; return $RC; }
holder(){ # UNIT: a foreign active unit (a sleep in its own session); prints nothing
  setsid sleep 600 < /dev/null > /dev/null 2>&1 & local p=$!; KILL+=("$p"); printf '%s %s\n' "$(od -An -N16 -tx1 /dev/urandom | tr -d ' \n')" "$p" > "$S/units/$1"; }
reap(){ # every process this scenario started: units, stand-ins, monitors (exact pids); then any process whose command
  # line names this scenario's own temp dir (orphans of a killed monitor: its journal follower)
  local f i p c; for f in "$S"/units/*; do [ -f "$f" ] || continue; case $f in *.inv) continue;; esac; read -r i p < "$f"; [ -n "$p" ] && [ "$p" != 0 ] && kill -TERM -- "-$p" 2>/dev/null; done
  p=$(cat "$S/qemu.pid" 2>/dev/null) && kill -TERM -- "-$p" 2>/dev/null
  for f in "$K"/arms/*/mon.pid; do [ -f "$f" ] && read -r p _ < "$f" && kill -TERM "$p" 2>/dev/null; done
  for p in "${KILL[@]}"; do kill -TERM "$p" 2>/dev/null; done; KILL=(); sleep 0.3
  for f in /proc/[0-9]*/cmdline; do p=${f#/proc/}; p=${p%/cmdline}; [ "$p" = $$ ] && continue
    c=$( { tr '\0' ' ' < "$f"; } 2>/dev/null) || continue; case $c in *"$T/"*) kill -TERM "$p" 2>/dev/null;; esac; done; }
waitfile(){ local i; for i in $(seq $(( $2 * 10 ))); do [ -e "$1" ] && return 0; sleep 0.1; done; return 1; }
waitcall(){ local i; for i in $(seq $(( $2 * 10 ))); do grep -q -- "$1" "$S/calls.log" 2>/dev/null && return 0; sleep 0.1; done; return 1; }
upto(){ run s0 && run s1 && run cutover; }
stops(){ grep ' systemctl stop ' "$S/calls.log" 2>/dev/null | sed 's/^[0-9.]* systemctl stop //' | paste -sd' '; }
alivessh(){ local t p; [ -f "$S/ssh-pids.log" ] || return 0; while read -r t p; do [ -d "/proc/$p" ] && [ "$(sed 's/.*) //' "/proc/$p/stat" 2>/dev/null | cut -d' ' -f1)" != Z ] && echo "$t:$p"; done < "$S/ssh-pids.log"; }
SS(){ cat "$T/lane/STAND-STATE.txt" "$T/uvg/STAND-STATE.txt"; }
both(){ grep -q -F -- "$1" "$T/lane/STAND-STATE.txt" && grep -q -F -- "$1" "$T/uvg/STAND-STATE.txt"; }

# ---------------------------------------------------------------------------------------------------- regression scenarios
sc_green(){ # A1 then B1 then exit (R8: one sleep branch: endpoint OFF + journal asleep edge; owner settings read ok)
  setup green; echo normal > "$S/shot.mode"
  upto; chk "green: s0, s1, cutover rc 0" '[ $RC = 0 ]'
  run arm A1; chk "green: arm A1 rc 0" '[ $RC = 0 ]'
  run arm B1; chk "green: arm B1 rc 0" '[ $RC = 0 ]'
  local A1=$K/arms/A1 B1=$K/arms/B1
  chk "green: A1 all eight phases valid, not stopped" "python3 -I -c 'import json,sys; j=json.load(open(sys.argv[1])); ph=j[\"phases\"]; sys.exit(not (len(ph)==8 and all(r[\"valid\"] for r in ph.values()) and not j[\"stop\"][\"stopped\"]))' $A1/score.json"
  chk "green: A1 burst exposure ok (dN >= 1000)" "python3 -I -c 'import json,sys; j=json.load(open(sys.argv[1])); sys.exit(not all(v==\"ok\" for v in j[\"burst_exposure\"].values()))' $A1/score.json"
  chk "green: B1 relative rule matched to A1 on every phase, pass" "python3 -I -c 'import json,sys; j=json.load(open(sys.argv[1])); r=j[\"c2a_rel\"]; sys.exit(not (len(r)==8 and all(v[\"result\"]==\"pass\" for v in r.values())))' $B1/score.json"
  chk "green: B1 mapper reasserts reported separately (dM), A1 has none" "python3 -I -c 'import json,sys; a=json.load(open(sys.argv[1])); b=json.load(open(sys.argv[2])); sys.exit(not (a[\"dM\"] is None and b[\"dM\"]>0))' $A1/mon-idle1.json $B1/mon-idle1.json"
  chk "green R8 (a): sleep evidence in both arms and cycles = endpoint OFF + the journal asleep edge after the sleep call (no sleep capture); wake = endpoint ON + the journal awake edge after the wake call; no sleep kind, no cmp" "for a in $A1 $B1; do for c in 1 2; do grep -q '\"state\": \"off\"' \$a/sleep\$c-frame.json && grep -q '\"want\": \"off\"' \$a/sleep\$c-edge.json && grep -q '\"ok\": true' \$a/sleep\$c-edge.json && grep -q '\"want\": \"on\"' \$a/wake\$c-edge.json && grep -q '\"ok\": true' \$a/wake\$c-edge.json && [ ! -e \$a/sleep\$c.kind ] && [ ! -e $K/run-\${a##*/}-sleep\$c-half.png ] || exit 1; done; done"
  chk "green R8 (b): each arm's boot read the owner's settings before workload (guest-dset ok: displaysleep 0, idleTime 0, dima unlocked; dset before burst1); no dwake session; the endpoint ON before every burst and pre-sleep capture; every phase but sleep steady ON in both arms" "for a in $A1 $B1; do grep -q '\"ok\": true' \$a/guest-dset.json && grep -q '\"screen_locked\": \"no\"' \$a/guest-dset.json && for c in 1 2; do grep -q '\"state\": \"on\"' \$a/burst\$c-pre-frame.json && grep -q '\"state\": \"on\"' \$a/pre-sleep\$c-frame.json || exit 1; done; python3 -I -c 'import json,sys; s=json.load(open(sys.argv[1]))[\"phases\"]; sys.exit(not all(s[n][\"display\"]=={\"begin\":(\"off\" if n.startswith(\"sleep\") else \"on\"),\"end\":(\"off\" if n.startswith(\"sleep\") else \"on\"),\"transitions\":[]} for n in s))' \$a/score.json || exit 1; done && ! grep -q ' ssh dwake' $S/calls.log && [ \"\$(awk '\$2==\"ssh\"{print \$3}' $S/calls.log | grep -E '^(dset|burst1)\$' | paste -sd' ')\" = 'dset burst1 dset burst1' ]"
  chk "green R8 (c): B1's relative rule matched every phase to A1 with the same steady display (sleep phases off, the others on)" "python3 -I -c 'import json,sys; b=json.load(open(sys.argv[1]))[\"phases\"]; a=json.load(open(sys.argv[2]))[\"phases\"]; sys.exit(not all(b[n][\"rel\"][\"result\"]==\"pass\" and b[n][\"rel_match\"][\"arm\"]==\"A1\" and b[n][\"display\"]==a[n][\"display\"] and b[n][\"display\"][\"begin\"]==(\"off\" if n.startswith(\"sleep\") else \"on\") for n in b))' $B1/score.json $A1/score.json"
  chk "green: wakes ok: rt, wake capture, WS reports (both arms, both cycles)" "ls $A1/wake1.ok $A1/wake2.ok $B1/wake1.ok $B1/wake2.ok >/dev/null"
  # R9 F3: the acceptance record carries each complete cycle's sleep/wake receipts (the files the sequence wrote)
  chk "green R9 F3: score.json carries each cycle's receipts in both arms (sleep<c>-frame OFF, sleep<c>-edge off, wake<c>-pre-frame ON, wake<c>-edge on, ok), nothing unresolved, part-1 credit full" "for a in $A1 $B1; do python3 -I -c 'import json,sys; j=json.load(open(sys.argv[1])); w=j[\"wakes\"]; sys.exit(not (all(w[c][\"ok\"] and w[c][\"unresolved\"]==[] and w[c][\"sleep_frame\"][\"file\"]==\"sleep%s-frame.json\"%c and w[c][\"sleep_frame\"][\"receipt\"][\"state\"]==\"off\" and w[c][\"sleep_edge\"][\"receipt\"][\"want\"]==\"off\" and w[c][\"sleep_edge\"][\"receipt\"][\"ok\"] is True and w[c][\"wake_frame\"][\"file\"]==\"wake%s-pre-frame.json\"%c and w[c][\"wake_frame\"][\"receipt\"][\"state\"]==\"on\" and w[c][\"wake_edge\"][\"receipt\"][\"want\"]==\"on\" and w[c][\"wake_edge\"][\"receipt\"][\"ok\"] is True for c in (\"1\",\"2\")) and j[\"acceptance\"][\"outside_part1_acceptance\"][\"unresolved_sleep_wake\"]=={} and j[\"acceptance\"][\"part1_credit\"]==\"full\"))' \$a/score.json || exit 1; done"
  # R9 F2: the boot gate took lockstate's record (L117's ported witness) on the complete registry lines
  chk "green R9 F2: guest-dset.json in both arms holds lockstate's record (parse ok, one console session, user_match yes, lock key absent, IOConsoleLocked No, screen_locked no) and the autoLoginUserScreenLocked observation (rc 1, key absent), and the body has both root lines" "for a in $A1 $B1; do grep -q '\"lock_record\": \"console_user=dima on_console=Yes screen_locked=no ioreg_rc=0 sessions=1 console_sessions=1 user_match=yes lock_key=absent console_locked=No parse=ok\"' \$a/guest-dset.json && python3 -I -c 'import json,sys; o=json.load(open(sys.argv[1]))[\"autologin_screen_locked\"]; sys.exit(not (o[\"rc\"]==1 and \"autoLoginUserScreenLocked) does not exist\" in o[\"value\"]))' \$a/guest-dset.json &&[ \$(grep -c '^\"IOConsoleUsers\" = ' \$a/g/dset.body) = 1 ] && [ \$(grep -c '^\"IOConsoleLocked\" = No\$' \$a/g/dset.body) = 1 ] || exit 1; done"
  # R9 F1: every closed phase scored and no relative comparison left pending or unresolved at MON.END
  chk "green R9 F1: MON.END in both arms: every phase closed and scored, none pending, B1 relative_unscored []" "for a in $A1 $B1; do python3 -I -c 'import json,sys; e=json.load(open(sys.argv[1]))[\"end\"]; c=e[\"closed_phases\"]; sys.exit(not (len(c)==8 and e[\"closed_not_scored\"]==[] and e[\"relative_unscored\"]==[] and not any(\"rel_pending\" in v for v in c.values())))' \$a/mon-arm.json || exit 1; done"
  chk "green: tuple, guest id/drv/irqs/tools/pred ok in both arms; B1 compared with A1's pins" "for a in $A1 $B1; do for f in tuple guest-id guest-drv guest-irqs guest-tools guest-pred c4-final ready; do grep -q '\"ok\": true' \$a/\$f.json || exit 1; done; done; ls $K/guest-drv.pin $K/guest-irqs.pin $K/guest-tools.pin >/dev/null"
  # R5 (F1 simplification, F6): no live probe; C4 = tboot (before workload) + tfinal, each from the boot epoch with its
  # captured stderr, tfinal's cutoff after tboot's
  chk "green R5: C4 from tboot and tfinal only: both ok, from the boot epoch, final cutoff after the boot-wide one" "[ ! -e $A1/guest.tsv ] && for a in $A1 $B1; do python3 -I -c 'import json,sys; b=json.load(open(sys.argv[1])); f=json.load(open(sys.argv[2])); sys.exit(not (b[\"ok\"] is True and f[\"ok\"] is True and f[\"cutoff_guest_epoch\"] > b[\"cutoff_guest_epoch\"]))' \$a/c4-boot.json \$a/c4-final.json || exit 1; done"
  chk "green R5: one-line BOOT PASS terminals bound to each arm's complete join; pre-submit tuples equal to S0" "for x in A1 B1; do [ \$(grep -c '' $K/arms/\$x/boot-pass.txt) = 1 ] && grep -q \"^BOOT PASS arm=\$x .* hardstop=no prior=none prior_boots=none\$\" $K/arms/\$x/boot-pass.txt && grep -q '\"ok\": true' $K/arms/\$x/tuple-presubmit.json || exit 1; done"
  # R6 F4/F1: every arm's witnesses on its authenticated boot; every watcher quiesced (DISARMED) before its stop
  chk "green R6: BOOT PASS names id_sha; both C4 records read the arm's authenticated boot (epoch and UUID = guest-id)" "for a in $A1 $B1; do grep -q ' id_sha=[0-9a-f]\\{64\\} ' \$a/boot-pass.txt && python3 -I -c 'import json,sys; i=json.load(open(sys.argv[1])); sys.exit(not all(json.load(open(f)).get(\"boot_uuid\")==i[\"boot_uuid\"].upper() and json.load(open(f)).get(\"boot_epoch\")==i[\"boot_epoch\"] for f in sys.argv[2:]))' \$a/guest-id.json \$a/c4-boot.json \$a/c4-final.json || exit 1; done"
  chk "green R7 (W) (R8: no dwake): every capture preceded by the endpoint ON; per-phase display states recorded in both arms" "for a in $A1 $B1; do for c in 1 2; do grep -q '\"state\": \"on\"' \$a/pre-sleep\$c-frame.json && grep -q '\"state\": \"on\"' \$a/wake\$c-pre-frame.json || exit 1; done; python3 -I -c 'import json,sys; s=json.load(open(sys.argv[1])); sys.exit(not (len(s[\"phases\"])==8 and all(p[\"display\"][\"begin\"] in (\"on\",\"off\") and p[\"display\"][\"end\"] in (\"on\",\"off\") and isinstance(p[\"display\"][\"transitions\"], list) for p in s[\"phases\"].values())))' \$a/score.json || exit 1; done"
  chk "green R6: each arm's watcher was quiesced before its stop: DISARMED (every thread stopped, no trigger)" "for a in $A1 $B1; do [ \$(grep -c '' \$a/watch-stop.txt) = 1 ] && grep -q 'DISPOSITION=DISARMED every thread of pid [0-9]* stopped' \$a/watch-stop.txt && grep -q '\"disposition\": \"DISARMED\"' \$a/score.json || exit 1; done"
  chk "green R5: the monitor sessions were reaped (no member left) and nothing of them runs" "grep -q 'monitor session [0-9]*: no member left' $K/seq.log && [ -z \"\$(followers)\" ]"
  chk "green: the monitor was alive at every guest action and capture between readiness and MON.END" "[ -s $S/monlive.log ] && ! grep -q mon=dead $S/monlive.log && grep -q 'ssh burst1 mon=alive' $S/monlive.log && grep -q 'ctl shot B1-wake2 mon=alive' $S/monlive.log && grep -q 'ssh tfinal mon=alive' $S/monlive.log"
  chk "green: only the recorded per-arm invocations were stopped (R6: the watcher first)" "[ \"\$(stops)\" = 'l126-iw-102-A1 l126-ser-102-A1 l126-iw-102-B1 l126-ser-102-B1' ]"
  chk "green: every guest session pinned (StrictHostKeyChecking=yes, window known_hosts)" "! grep ' ssh ' $S/calls.log | grep -q -v 'strict=1 kh=$K/guest.known_hosts'"
  chk "green: the bound PID's journal collected with the arm header (boot and end)" "head -1 $A1/journal-pid*-boot.txt | grep -q '^# arm=A1 pid=' && ls $B1/journal-pid*-end.txt > /dev/null"
  # R11 (consultation H9): an owned serial capture that stayed empty (the real VM 102 guest writes nothing to it) is no
  # panic coverage: the score says unavailable (serial empty); a non-empty capture keeps R10's text
  chk "green: serial capture owned per arm; panic telemetry = serial if the capture has bytes, else unavailable (serial empty)" "[ -f $A1/own-serial ] && if [ -s $A1/serial.log ]; then grep -q 'serial console capture' $A1/score.json; else grep -q 'unavailable (serial empty' $A1/score.json; fi"
  # R4 additions to the regression set (F2, F4, F5, F6)
  chk "green R4: score.json carries the acceptance record (c2a PASS, part-1 credit full) and the monitor's end record" "python3 -I -c 'import json,sys; j=json.load(open(sys.argv[1])); a=j[\"acceptance\"]; e=j[\"monitor_end\"]; sys.exit(not (a[\"c2a_violations\"]==[] and a[\"part1_credit\"]==\"full\" and e[\"final_poll\"].startswith(\"ok\") and e[\"closed_not_scored\"]==[] and len(e[\"closed_phases\"])==8))' $A1/score.json"
  chk "green R4: S0 tuple bound the configured disks by full path (efidisk0, virtio0), reviewed both readconfigs, scope C and the hook chain" "python3 -I -c 'import json,sys; j=json.load(open(sys.argv[1])); sys.exit(not (sorted(c[\"key\"] for c in j[\"conf_disks\"])==[\"efidisk0\",\"virtio0\"] and [r[\"review\"] for r in j[\"readconfig_review\"]]==[\"no storage\",\"memory backend memory-backend-memfd (no file)\"] and len(j[\"scope_c_writable\"])==4 and j[\"hook_chain\"][\"previous_hookscript\"] is None))' $K/s0-tuple.json"
  chk "green R4: the stock driver UUIDs, the shared <0x25 1> route and INTID 37 recorded" "grep -q '\"uuid\": \"A232D9E4' $A1/guest-drv.json && grep -q -F '\"route_expected\": [' $A1/guest-irqs.json && grep -q '\"intid_expected\": 37' $A1/ready.json"
  # R11 (H2 + the coordinator's live ESP read): armgl admitted and the anisette kext recorded (not gated), both pinned by A1
  chk "green R11: A1's drv admits dev.uniqvgpu.armgl and records org.applevirgl.VmmHideAnisette (0.1.0); B1 matches A1's pin" "for a in $A1 $B1; do grep -q '\"bundle\": \"dev.uniqvgpu.armgl\"' \$a/guest-drv.json && grep -q '\"bundle\": \"org.applevirgl.VmmHideAnisette\"' \$a/guest-drv.json || exit 1; done && grep -q 'VmmHideAnisette' $K/guest-drv.pin"
  chk "green R4: boot checks before workload in both arms (tboot C4 from the boot epoch with its cutoff, console/Finder witness, disk log)" "for a in $A1 $B1; do grep -q '\"ok\": true' \$a/c4-boot.json && grep -q '\"cutoff_guest_epoch\": [0-9]' \$a/c4-boot.json && grep -q '\"finder_session\": true' \$a/gstate-boot.json && grep -q '\"ok\": true' \$a/disklog.json || exit 1; done; grep -q '\"bootuuid\"' $B1/gstate-boot.json && grep -q '\"prev\": {' $B1/gstate-boot.json"
  chk "green R4: every restart joined to its sole restart dir; B1's running-branch restart has A1's pre-read attached" "[ \$(ls $K/phase/join-arm-A1-*.txt $K/phase/join-arm-B1-*.txt $K/phase/join-exit-*.txt 2>/dev/null | grep -c -v '\\.before\$\\|\\.after\$') -ge 2 ] && grep -q '^new: 1 ' $K/phase/join-arm-B1-*[0-9].txt && grep -q '^pre-read attached and compared' $K/phase/join-arm-B1-*[0-9].txt && grep -q '^hard-stop: no' $K/phase/join-arm-B1-*[0-9].txt && grep -q 'join result: complete' $K/phase/join-arm-B1-*[0-9].txt"
  chk "green R4: the wake witness gates the ssh round trip itself and records the fence separately" "grep -q '^ssh_rt_ms=[0-9]' $B1/wake2-rt.txt && grep -q '^fence_and_step_ms=[0-9]' $B1/wake2-rt.txt"
  run exit; chk "green: exit rc 0" '[ $RC = 0 ]'
  chk "green: restart budgets passed as RESTART_S (arms 900, exit 700)" "[ \"\$(awk '{print \$2}' $S/restart_s.log | paste -sd' ')\" = 'RESTART_S=900 RESTART_S=900 RESTART_S=700' ]"
  chk "green: handed over: 62 restored, 63 gone, seat and client restored, claim released" "[ \"\$(sha $T/etc/dd102/62-l125-vm102-smoke22.conf)\" = \"\$(grep DROPIN62_S0 $K/params | cut -d= -f2)\" ] && [ ! -e $T/etc/dd102/63-l125-vm102-displays.conf ] && [ ! -e $T/etc/seat.conf ] && [ \"\$(sha $T/bin/qdev-panelctl)\" = \"\$(grep CLIENT_S0 $K/params | cut -d= -f2)\" ] && [ \"\$(cat $T/lane/lock.state)\" = released ] && [ -e $K/phase/exit.done ]"
  chk "green R4: exit: the loaded 102 unit reloaded and verified; the exit handoff (no obligation) and the restoration in both STAND-STATE files" "[ \"\$(systemctl show -p NeedDaemonReload --value qdev-host-device@102-gpu0r)\" = no ] && ls $K/exit-unit-*.txt > /dev/null && both 'no hard-stop obligation is pending' && both 'INTx control restoration: '"
  timeout 30 bash "$SEQ" final > "$T/out-final.txt" 2>&1
  chk "green: final with two arms is INCONCLUSIVE (no score for A2, B2)" "grep -q INCONCLUSIVE $T/out-final.txt"
  reap; }

sc_foreign(){ # a foreign intx-watch-102 at S0: read-only triage, nothing stopped, no 104 state call before the pin
  setup foreign; holder intx-watch-102; local hp=${KILL[-1]}
  run s0; chk "foreign: s0 refuses (rc 4) and latches L126.STOP" '[ $RC = 4 ] && [ -e $K/L126.STOP ]'
  chk "foreign: the foreign watcher is still running; nothing was stopped" "kill -0 $hp && [ -z \"\$(stops)\" ]"
  chk "foreign: no PANEL.STOP; state 104 not called without a pin; stop-show and inventory ran" "[ ! -e $K/PANEL.STOP ] && ! grep -q ' state ' $S/ctl-calls.log && grep -q ' stop-show' $S/ctl-calls.log && grep -q ' inventory' $S/ctl-calls.log"
  chk "foreign: bounded (< 20 s)" "[ \${EL%.*} -lt 20 ]"
  run s1; chk "foreign: s1 refused after the latch (rc 3)" '[ $RC = 3 ]'
  run exit; chk "foreign: exit refuses: no claim was taken (rc 3)" '[ $RC = 3 ]'
  reap; }

sc_ownstop(){ # a host STOP mid-workload: the in-flight burst is cancelled; only recorded invocations stopped; then exit
  setup ownstop; upto; echo 30 > "$S/guest/burst.delay"
  run arm A1 & local rp=$!
  waitfile "$K/arms/A1/mon.ready" 60; holder intx-watch-102; local hp=${KILL[-1]}
  waitcall ' ssh burst1 ' 30
  local t0; t0=$(date +%s.%N); echo 1 > "$S/fail_total"; wait $rp; RC=$?; local dt; dt=$(echo "$(date +%s.%N) - $t0" | bc); dt=${dt%.*}; dt=${dt:-0}
  chk "ownstop: arm stops (rc 4) on intx_fail_total=1 via the monitor" "[ \$RC = 4 ] && grep -q 'intx_fail_total=1' $K/arms/A1/MON.STOP"
  chk "ownstop: the 30 s burst was cancelled: STOP to exit in ${dt%.*} s (< 15 s)" "[ ${dt%.*} -lt 15 ]"
  chk "ownstop: only l126-iw-102-A1 and l126-ser-102-A1 stopped; the foreign intx-watch-102 runs" "[ \"\$(stops)\" = 'l126-iw-102-A1 l126-ser-102-A1' ] && kill -0 $hp"
  chk "ownstop: the bound PID's journal collected at STOP; claim kept; no PANEL.STOP" "ls $K/arms/A1/journal-pid*-stop.txt >/dev/null && [ \"\$(cat $T/lane/lock.state)\" = held ] && [ ! -e $K/PANEL.STOP ]"
  rm -f "$S/guest/burst.delay"
  run exit; chk "ownstop: exit after the STOP rc 0 (guarded stop, rollback, release)" "[ \$RC = 0 ] && grep -q 'restart stopped' $S/ctl-calls.log && [ \"\$(cat $T/lane/lock.state)\" = released ]"
  reap; }

sc_reinv(){ # the owned watcher unit replaced by another invocation: STOP, and that invocation is left alone
  setup reinv; upto; run arm A1 & local rp=$!
  waitfile "$K/arms/A1/mon.ready" 60; holder l126-iw-102-A1; local hp=${KILL[-1]}; wait $rp; RC=$?
  chk "reinv: monitor STOP (not the recorded invocation)" "[ \$RC = 4 ] && grep -q 'not its recorded active invocation' $K/arms/A1/MON.STOP"
  chk "reinv: the other invocation was not stopped; the owned serial was" "kill -0 $hp && [ \"\$(stops)\" = 'l126-ser-102-A1' ]"
  reap; }

sc_inject(){ # NAME FILE-ACTION EXPECT: one live STOP source during A1 after readiness
  setup "$1"; upto; run arm A1 & local rp=$!
  waitfile "$K/arms/A1/mon.ready" 60; eval "$2"; local t0; t0=$(date +%s); wait $rp; RC=$?
  chk "$1: monitor STOP [$3] within ${4:-10} s, arm rc 4" "[ \$RC = 4 ] && grep -q -- '$3' $K/arms/A1/MON.STOP && [ \$(( \$(date +%s) - $t0 )) -lt ${4:-10} ]"
  reap; }

sc_sleep(){ # NAME SETUP EXPECT: a sleep/wake evidence refusal in cycle 1
  setup "$1"; eval "$2"; upto; run arm A1
  chk "$1: refused (rc 4): $3" "[ \$RC = 4 ] && grep -q -- '$3' $K/L126.STOP && [ ! -e $K/arms/A1/wake1.ok ]"
  reap; }

sc_partial(){ # a STOP in s1 (B fails to stage): exit verifies the stopped VM directly, unwinds nothing it did not apply
  setup partial; run s0; echo 4 > "$S/fail.stage"; echo "*$PKGN_B*" > "$S/fail.stage.match"; run s1
  chk "partial: s1 STOP at the B stage (rc 4), claim held" "[ \$RC = 4 ] && [ \"\$(cat $T/lane/lock.state)\" = held ]"
  rm -f "$S/fail.stage"; run exit
  chk "partial: exit rc 0 without any restart (no slot): stopped terminal verified directly" "[ \$RC = 0 ] && ! grep -q ' restart ' $S/ctl-calls.log && grep -q ' mf-show' $S/ctl-calls.log && ! grep -q ' mf-rollback' $S/ctl-calls.log"
  chk "partial: released" "[ \"\$(cat $T/lane/lock.state)\" = released ] && [ -e $K/phase/exit.done ]"
  reap; }

# (ER/TR are set before the scenarios: the harness EXIT_RESERVE_S and TRIAGE_RESERVE_S)
sc_budget(){ # the window budget: an arm refused without ARM_NEED_S, a step cut to the budget, a restart refused before submit
  setup budget1; upto; echo $(( $(date +%s) + ER + TR + 10 - 5 )) > "$K/phase/deadline.new"; mv "$K/phase/deadline.new" "$K/phase/deadline"
  run arm A1; chk "budget: arm refused at its first step without ARM_NEED_S above both reserves (rc 4), nothing restarted" "[ \$RC = 4 ] && ! grep -q ' restart ' $S/ctl-calls.log"
  reap
  setup budget2; upto; echo $(( $(date +%s) + ER + TR + 18 )) > "$K/phase/deadline.new"; mv "$K/phase/deadline.new" "$K/phase/deadline"; echo 60 > "$S/delay.state"
  run arm A1; chk "budget: the in-flight step cut to the budget (latched < 25 s after the arm start, before both reserves; rc 4)" "[ \$RC = 4 ] && grep -q 'step cap' $K/L126.STOP && [ \$(( \$(stat -c %Y $K/L126.STOP) - T0RUN )) -lt 25 ]"
  chk "budget: triage's read-only calls ran bounded (stop-show, inventory, state 104 after the pin)" "grep -q 'triage ctl stop-show rc=0' $K/seq.log && grep -q 'triage ctl inventory rc=0' $K/seq.log && grep -q 'triage ctl state rc=' $K/seq.log"
  reap
  setup budget3; upto; echo $(( $(date +%s) + ER + TR + 40 )) > "$K/phase/deadline.new"; mv "$K/phase/deadline.new" "$K/phase/deadline"
  run arm A1; chk "budget: the restart refused before submit (avail - 60 < RESTART_MIN_S)" "[ \$RC = 4 ] && grep -q 'the restart needs' $K/L126.STOP && ! grep -q ' restart ' $S/ctl-calls.log"
  reap; }

sc_guestbind(){ # the guest presents another host key; the tuple changed after S0; S0 without / with another virtio0 disk
  setup hostkey; upto; ssh-keygen -q -t ed25519 -N '' -C '' -f "$T/keys/other"; cut -d' ' -f1,2 "$T/keys/other.pub" > "$S/hostkey.line"
  run arm A1; chk "hostkey: refused before any guest session (keyseen), rc 4" "[ \$RC = 4 ] && grep -q 'gx keyseen' $K/L126.STOP && ! grep -q ' ssh ' $S/calls.log"
  reap
  setup tuple; upto; printf 'x' >> "$T/disk/base.raw"
  # R5 F4: the changed backing is now caught by the pre-submit revalidation (tuple-pin --against), before the restart
  run arm A1; chk "tuple: a changed immutable backing stops the arm before the restart is submitted (rc 4; R5 pre-submit)" "[ \$RC = 4 ] && grep -q 'tuple-pin .*--against' $K/L126.STOP && grep -q 'refs differs from the S0 pin' $K/arms/A1/tuple-presubmit.txt && ! grep -q ' restart ' $S/ctl-calls.log && ! grep -q 'ssh burst' $S/calls.log"
  reap
  setup nodisk; python3 -I -c 'import shlex,sys; a=shlex.split(open(sys.argv[1]).read()); i=[j for j in range(len(a)-1) if "drive-virtio0" in a[j+1] and a[j] in ("-blockdev","-drive")][0]; del a[i:i+2]; print(" ".join(shlex.quote(x) for x in a))' "$S/showcmd.txt" > "$S/showcmd.new"; mv "$S/showcmd.new" "$S/showcmd.txt"
  run s0; chk "nodisk: S0 refuses a command line without the configured virtio0 disk (rc 4)" "[ \$RC = 4 ] && grep -q 'tuple-pin' $K/L126.STOP && grep -q 'configured disk virtio0' $K/s0-tuple.txt"
  reap
  setup wrongvol; showcmd "$T/zvol/rpool/data/vm-103-disk-1" > "$S/showcmd.txt"
  run s0; chk "wrongvol: S0 refuses virtio0 served from another volume (rc 4)" "[ \$RC = 4 ] && grep -q 'tuple-pin' $K/L126.STOP && grep -q 'not the volume' $K/s0-tuple.txt"
  reap; }

# ---------------------------------------------------------------------------------------------------- R4 scenarios
sc_mondeath(){ # F1: the bound monitor dies (SIGKILL, no STOP record) during a 30 s burst
  setup mondeath; upto; echo 30 > "$S/guest/burst.delay"
  run arm A1 & local rp=$!
  waitfile "$K/arms/A1/mon.ready" 60; waitcall ' ssh burst1 ' 30; sleep 1
  local mp t0 dt; read -r mp _ < "$K/arms/A1/mon.pid"; t0=$(date +%s.%N); kill -KILL "$mp"; wait $rp; RC=$?; dt=$(echo "$(date +%s.%N) - $t0" | bc); dt=${dt%.*}; dt=${dt:-0}
  chk "mondeath: the arm stops (rc 4)" '[ $RC = 4 ]'
  dchk "mondeath: the in-flight burst is cancelled at the monitor's death: STOP to exit in ${dt%.*} s (< 10 s)" "[ ${dt%.*} -lt 10 ] && grep -q 'monitor' $K/L126.STOP"
  reap; }

sc_nestedssh(){ # F1: a STOP during the burst: no ssh client (nested under timeout) outlives the cancelled step
  setup nestedssh; upto; echo 30 > "$S/guest/burst.delay"
  run arm A1 & local rp=$!
  waitfile "$K/arms/A1/mon.ready" 60; waitcall ' ssh burst1 ' 30; sleep 1
  echo 1 > "$S/fail_total"; wait $rp; RC=$?; sleep 1
  chk "nestedssh: the arm stops (rc 4) on the monitor STOP" "[ \$RC = 4 ] && grep -q 'intx_fail_total=1' $K/arms/A1/MON.STOP"
  local al; al=$(alivessh)
  dchk "nestedssh: no ssh client outlives the cancelled step (alive: [$al])" "[ -z \"$al\" ]"
  reap; }

sc_earlytrig(){ # F1: the owned watcher fires during the burst; its snapshot takes 8 s
  setup earlytrig; upto; echo 30 > "$S/guest/burst.delay"; echo 8 > "$S/watch.snapshot_s"
  run arm A1 & local rp=$!
  waitfile "$K/arms/A1/mon.ready" 60; waitcall ' ssh burst1 ' 30; touch "$S/watch.fire"; wait $rp; RC=$?
  chk "earlytrig: monitor STOP on trigger.txt, arm rc 4" "[ \$RC = 4 ] && grep -q 'trigger.txt' $K/arms/A1/MON.STOP"
  dchk "earlytrig: the fired watcher finished its snapshot (TRIGGERED, marker) before the ownership cleanup" "[ -e $K/arms/A1/intx-watch/TRIGGERED ] && [ -e $K/arms/A1/INTX-WATCH.marker ] && grep -q '^terminal: COMPLETE' $K/arms/A1/triage-snapshot.txt"
  chk "earlytrig: the watcher invocation is not running after the arm" "! systemctl is-active l126-iw-102-A1 > /dev/null"
  reap; }

sc_burstfail(){ # F1 coverage: a failed burst terminal (rc 1) is a STOP; the monitor and the owned units end
  setup burstfail; upto; echo 1 > "$S/guest/burst.rc"; run arm A1
  chk "burstfail: STOP on the burst terminal (rc 4), no wake evidence" "[ \$RC = 4 ] && grep -q 'gx burst' $K/L126.STOP && [ ! -e $K/arms/A1/wake1.ok ]"
  chk "burstfail: the monitor and both owned units ended" "read -r mp _ < $K/arms/A1/mon.pid; [ ! -d /proc/\$mp ] && ! systemctl is-active l126-iw-102-A1 > /dev/null && ! systemctl is-active l126-ser-102-A1 > /dev/null"
  reap
  setup burstnoterm; upto; printf 'osascript: execution error (double)\n' > "$S/guest/burst"; run arm A1
  chk "burstnoterm: a burst with rc 0 but no BURST_DONE terminal is a STOP (rc 4)" "[ \$RC = 4 ] && grep -q 'gx burst' $K/L126.STOP && [ ! -e $K/arms/A1/wake1.ok ]"
  reap; }

sc_heldclaim(){ # F3: lock-take wrote and read back its claim, then its STAND-STATE append failed (rc 4): a live partial claim
  setup heldclaim; run s0; touch "$S/fail.lock-take-append"; run s1
  chk "heldclaim: s1 STOP (rc 4) with the claim live (lock.state held)" "[ \$RC = 4 ] && [ \"\$(cat $T/lane/lock.state)\" = held ] && [ ! -e $K/phase/claim.done ]"
  rm -f "$S/fail.lock-take-append"; run exit
  dchk "heldclaim: exit recovers the positively identified partial claim and releases it (rc 0)" "[ \$RC = 0 ] && [ \"\$(cat $T/lane/lock.state)\" = released ] && ls $K/phase/claim-partial-*.txt > /dev/null"
  reap; }

sc_reloadfail(){ # F3: the exit's daemon-reload fails after the units rollback; the retry must reload and verify
  setup reloadfail; upto; echo 4 > "$S/fail.daemon-reload"; run exit
  chk "reloadfail: the first exit stops (rc 4) at the reload; claim kept" "[ \$RC = 4 ] && [ \"\$(cat $T/lane/lock.state)\" = held ]"
  rm -f "$S/fail.daemon-reload"; run exit
  chk "reloadfail: the retry exit rc 0, released" "[ \$RC = 0 ] && [ \"\$(cat $T/lane/lock.state)\" = released ]"
  dchk "reloadfail: released only with the loaded 102 unit reloaded (NeedDaemonReload=no, 62 among its drop-ins)" "[ \"\$(systemctl show -p NeedDaemonReload --value qdev-host-device@102-gpu0r)\" = no ] && systemctl show -p DropInPaths --value qdev-host-device@102-gpu0r | grep -q 62-l125"
  reap; }

sc_exitretry(){ # F3: after an arm, the exit's guarded stop and rollbacks succeed, then its reload fails; the retry
  setup exitretry; upto; run arm A1; chk "exitretry: arm A1 rc 0" '[ $RC = 0 ]'
  echo 4 > "$S/fail.daemon-reload"; run exit
  local sh1=released; [ -e "$K/seat.held" ] && sh1=held    # R4 rolls back units, client and seat before the reload
  chk "exitretry: the first exit stops (rc 4) at the reload after the guarded stop; claim kept (seat hold after it: $sh1)" "[ \$RC = 4 ] && grep -q 'restart stopped' $S/ctl-calls.log && [ \"\$(cat $T/lane/lock.state)\" = held ]"
  rm -f "$S/fail.daemon-reload"; run exit
  dchk "exitretry: the retry completes (rc 0, released) on the joined first stop, with the loaded unit reloaded and verified" "[ \$RC = 0 ] && [ \"\$(cat $T/lane/lock.state)\" = released ] && [ \"\$(systemctl show -p NeedDaemonReload --value qdev-host-device@102-gpu0r)\" = no ] && [ \$(grep -c ' restart stopped' $S/ctl-calls.log) = 1 ] && both 'the guarded stop joined in'"
  reap; }

sc_reserveedge(){ # F3: a STOP near the reserve boundary with slow read-only controller calls in triage
  setup reserveedge; upto; local dl=$(( $(date +%s) + ER + TR + 18 )); echo "$dl" > "$K/phase/deadline.new"; mv "$K/phase/deadline.new" "$K/phase/deadline"
  echo 30 > "$S/delay.state"; echo 30 > "$S/delay.inventory"; run arm A1
  chk "reserveedge: the arm stops (rc 4)" '[ $RC = 4 ]'
  dchk "reserveedge: triage ended by deadline - EXIT_RESERVE_S (ended $(( TEND - (dl - ER) )) s after it)" "[ $TEND -le $(( dl - ER + 1 )) ]"
  reap; }

PEND="2026-12-11T11:02:00Z L117 icons stop handoff (exit): VM 102 hard-stop obligations: restart restart-20261211T105500Z-4242: stop record [submitted: qm stop 102 rc=0] => hard stop yes (stop record: submitted, rc 0); PENDING BOOT CHECK: the first authorized VM 102 boot after this must capture the console witness, the guest clock and the kernel disk-log witness before any workload. Accountable: the coordinator (86c833ac) assigns the next VM 102 boot and verifies the receipt; the next VM 102 lock holder runs the check."
sc_priorpend(){ # F5: L117's final hard stop is pending in both handoffs; A1 is the first authorized boot after it
  setup priorpend; printf '%s\n' "$PEND" >> "$T/lane/STAND-STATE.txt"; printf '%s\n' "$PEND" >> "$T/uvg/STAND-STATE.txt"
  upto; chk "priorpend: s0, s1, cutover rc 0" '[ $RC = 0 ]'
  run arm A1; chk "priorpend: arm A1 rc 0" '[ $RC = 0 ]'
  dchk "priorpend: A1 linked its pre-workload boot check (console, clock, disk log) to restart-20261211T105500Z-4242 in both handoffs" "both 'A1 boot-check receipt for the prior VM 102 hard stop(s), before any workload: BOOT PASS arm=A1 ' && both 'hardstop=yes prior=restart-20261211T105500Z-4242 prior_boots=none' && [ \$(grep -n ' ssh disklog ' $S/calls.log | cut -d: -f1) -lt \$(grep -n ' ssh burst1 ' $S/calls.log | cut -d: -f1) ]"
  run exit; chk "priorpend: exit rc 0" '[ $RC = 0 ]'
  dchk "priorpend: after the discharge both handoffs end on 'no hard-stop obligation is pending' (a later reader sees none)" "python3 -I $K/bin/l126-mon.py pending --ss $T/lane/STAND-STATE.txt --ss $T/uvg/STAND-STATE.txt --out $T/pend-after.json > /dev/null && grep -q '\"pending\": false' $T/pend-after.json"
  reap; }

sc_pendagree(){ # F5: the two handoffs disagree (the obligation in one only): S0 must not proceed
  setup pendagree; printf '%s\n' "$PEND" >> "$T/lane/STAND-STATE.txt"
  run s0
  dchk "pendagree: S0 refuses (rc 4) when the stand handoffs disagree on the pending boot check" "[ \$RC = 4 ] && grep -q 'pending' $K/L126.STOP"
  reap; }

sc_exithard(){ # F5: the exit's guarded stop needed qm stop (ACPI expired): the obligation goes into both handoffs first
  setup exithard; upto; run arm A1; chk "exithard: arm A1 rc 0" '[ $RC = 0 ]'
  touch "$S/restart.hardstop"; run exit; chk "exithard: exit rc 0, released" "[ \$RC = 0 ] && [ \"\$(cat $T/lane/lock.state)\" = released ]"
  local rid; rid=$(sed -n 's/^restart: //p' $K/phase/join-exit-*[0-9].txt 2>/dev/null | head -1)
  dchk "exithard: PENDING BOOT CHECK for the exit's restart [$rid] in both handoffs, before the restoration and the release" "[ -n '$rid' ] && both 'PENDING BOOT CHECK' && both '$rid' && [ \$(grep -n 'PENDING BOOT CHECK' $T/lane/STAND-STATE.txt | tail -1 | cut -d: -f1) -lt \$(grep -n 'Claim released' $T/lane/STAND-STATE.txt | tail -1 | cut -d: -f1) ] && grep -q '^hard-stop: yes' $K/phase/join-exit-*[0-9].txt && grep -q '^pre-read attached and compared' $K/phase/join-exit-*[0-9].txt"
  reap; }

sc_rtslow(){ # F6: the authenticated round trip itself is gated (here RT_MAX_MS 3000; the stand 10000)
  C_RT_MAX_MS=3000 setup rtslow; echo 4 > "$S/guest/rt.delay"; upto; run arm A1
  dchk "rtslow: a 4 s authenticated ssh round trip fails the 3000 ms gate (rc 4, gx rt)" "[ \$RC = 4 ] && grep -q 'gx rt' $K/L126.STOP"
  reap; }

sc_realshape(){ # F4: VM 102's real command-line shape (-blockdev drives; L117 capture R5E) at S0
  SHAPE=blockdev; setup realshape; run s0
  dchk "realshape: S0 binds the -blockdev configured disks by full path (rc 0)" "[ \$RC = 0 ] && grep -q '\"key\": \"virtio0\"' $K/s0-tuple.json"
  reap; SHAPE=$SHAPE0; }

sc_altvol(){ # F4: virtio0 served from another storage's volume with the configured volume's basename
  setup altvol; showcmd "$T/alt/vm-102-disk-1" > "$S/showcmd.txt"; run s0
  dchk "altvol: S0 refuses a same-basename volume of another storage (rc 4)" "[ \$RC = 4 ] && grep -q 'not the volume' $K/s0-tuple.txt"
  reap; }

sc_rcdrive(){ # F4: a -readconfig introduces a drive outside VM 102's image dir
  setup rcdrive; printf '\n[drive "x0"]\n  file = "%s"\n  if = "none"\n' "$T/disk/base.raw" >> "$T/cfg/tb/102.cfg"; run s0
  dchk "rcdrive: S0 refuses a readconfig drive outside scope C (rc 4)" "[ \$RC = 4 ] && grep -q 'outside scope C' $K/s0-tuple.txt"
  reap; }

sc_hookchain(){ # F4: the hookscript the hook volume resolves to is not the reviewed one
  setup hookchain; printf '# changed\n' >> "$T/snippets/qdev-host-hook.pl"; run s0
  dchk "hookchain: S0 refuses a hookscript that is not the reviewed digest (rc 4)" "[ \$RC = 4 ] && grep -q 'hookscript' $K/s0-tuple.txt"
  reap; }

# ---------------------------------------------------------------------------------------------------- R5 scenarios
followers(){ # the live journal followers of this scenario's monitors (the journalctl double execs tail -F on $S/journal-*)
  local f p c; for f in /proc/[0-9]*/cmdline; do p=${f#/proc/}; p=${p%/cmdline}
    c=$( { tr '\0' ' ' < "$f"; } 2>/dev/null) || continue; case $c in "tail -n 0 -F $S/journal-"*) echo "$p";; esac; done | paste -sd' '; }
sc_monkill9(){ # R5 F1: the monitor is SIGKILLed during an active burst (and, for a monitor that probes the guest, during an
  # in-flight 20 s probe): no producer the monitor started (journal follower, probe ssh) may survive the arm's STOP
  setup monkill9; upto; echo 30 > "$S/guest/burst.delay"; echo 20 > "$S/guest/tprobe.delay"
  run arm A1 & local rp=$!
  waitfile "$K/arms/A1/mon.ready" 60; waitcall ' ssh burst1 ' 30; sleep 3
  local mp fl al as; read -r mp _ < "$K/arms/A1/mon.pid"; fl=$(followers); kill -KILL "$mp"; wait $rp; RC=$?; al=$(followers); as=$(alivessh)
  chk "monkill9: the arm stops (rc 4); the monitor's journal follower ran before the kill [$fl]" "[ \$RC = 4 ] && [ -n '$fl' ]"
  dchk "monkill9: no producer of the killed monitor (journal follower, probe ssh) survives the STOP (follower: [$al], ssh: [$as])" "[ -z '$al' ] && [ -z '$as' ]"
  reap; }

sc_endtrig(){ # R5 F1: the owned watcher fires after MON.END and before ownership cleanup; its snapshot takes 8 s
  setup endtrig; upto; echo 8 > "$S/watch.snapshot_s"
  run arm A1 & local rp=$!
  waitfile "$K/arms/A1/MON.END" 200; echo 4 > "$S/journal.delay"      # the end collection (jc end) takes 4 s
  local mp i; read -r mp _ < "$K/arms/A1/mon.pid"; for i in $(seq 300); do [ -d "/proc/$mp" ] || break; sleep 0.1; done
  touch "$S/watch.fire"; wait $rp; RC=$?
  chk "endtrig: the arm stops (rc 4) on the trigger seen after MON.END" "[ \$RC = 4 ] && grep -q -i 'trigger' $K/L126.STOP"
  dchk "endtrig: the snapshot completed (TRIGGERED) before the watcher was stopped" "[ -e $K/arms/A1/intx-watch/TRIGGERED ] && grep -q '^terminal: COMPLETE' $K/arms/A1/triage-snapshot.txt"
  reap; }

sc_cutalive(){ # R5 F2: a producer ignoring TERM is alive at the cut boundary: its teardown must end inside the budget
  setup cutalive; upto; echo 60 > "$S/guest/burst.delay"; touch "$S/guest/burst.ignterm"
  run arm A1 & local rp=$!
  waitfile "$K/arms/A1/mon.ready" 60; local B=$(( $(date +%s) + 25 )) lt
  echo $(( B + ER + TR )) > "$K/phase/deadline.new"; mv "$K/phase/deadline.new" "$K/phase/deadline"
  wait $rp; RC=$?; lt=$(date -d "$(head -1 "$K/L126.STOP" | cut -d' ' -f1)" +%s)
  chk "cutalive: the arm stops (rc 4) at the cut burst; no ssh client outlives it" "[ \$RC = 4 ] && grep -q 'burst' $K/L126.STOP && [ -z \"\$(alivessh)\" ]"
  dchk "cutalive: the cut step and its teardown ended inside the work budget (STOP latched $(( lt - B )) s after the budget end)" "[ $lt -le $B ]"
  reap; }

sc_relfail(){ # R5 F2: the controller's handoff append fails AFTER its release took effect (lock.state released first)
  setup relfail; upto; touch "$S/fail.lock-release-append"; run exit
  chk "relfail: the exit stops (rc 4) at the release; lock.state is released" "[ \$RC = 4 ] && [ \"\$(cat $T/lane/lock.state)\" = released ]"
  dchk "relfail: the STOP record names the claim RELEASED (not kept)" "grep -q 'claim RELEASED' $T/out-exit.txt"
  rm -f "$S/fail.lock-release-append"; run exit
  dchk "relfail: the retry does only the post-release records (rc 0, exit.done, one release call)" "[ \$RC = 0 ] && [ -e $K/phase/exit.done ] && [ \$(grep -c ' lock-release' $S/ctl-calls.log) = 1 ] && grep -q 'post-release retry' $T/uvg/STAND-STATE.txt"
  reap; }

sc_drift(){ # R5 F4: a scope-C hook input (VM 102's qdev-host VM json) drifts after S0: the boot must not be submitted
  setup drift; upto; printf '{"previous_hookscript": null, "vmid": 102, "drift": 1}\n' > "$T/etc/qdev-host/vms/102.json"
  run arm A1
  dchk "drift: the arm stops (rc 4) and the boot was never submitted (no restart call after the drift)" "[ \$RC = 4 ] && ! grep -q ' restart ' $S/ctl-calls.log"
  reap; }

sc_joinfail(){ # R5 F5: the join's directory comparison fails after a possible submission (ACPI expired, qm stop, rc 4)
  setup joinfail; upto; run arm A1; chk "joinfail: arm A1 rc 0" '[ $RC = 0 ]'
  touch "$S/comm.fail" "$S/restart.hardstop" "$S/restart.failafter"; run arm B1
  chk "joinfail: B1 stops (rc 4)" '[ $RC = 4 ]'
  dchk "joinfail: the possible hard stop stays PENDING in both handoffs (no 'nothing submitted' credit)" "both 'PENDING BOOT CHECK' && grep -q '^hard-stop: unknown' \$(ls $K/phase/join-arm-B1-*.txt | grep -v -e '\\.before\$' -e '\\.after\$')"
  reap; }

sc_a1review(){ # R5 F5: A1 after a pending prior hard stop shows an unreviewed compact E record (error -5)
  setup a1review; printf '%s\n' "$PEND" >> "$T/lane/STAND-STATE.txt"; printf '%s\n' "$PEND" >> "$T/uvg/STAND-STATE.txt"
  printf '2026-12-11 14:24:26.001 E  kernel[0:171] (apfs) apfs_vnop_read:880: disk3s5 read failed with error -5\n' >> "$S/guest/disklog"
  upto; run arm A1
  dchk "a1review: no passed receipt and no workload after an unreviewed A1 disk class (STOP before burst1)" "[ \$RC = 4 ] && ! grep -q 'A1 boot-check receipt' $T/lane/STAND-STATE.txt && ! grep -q ' ssh burst1 ' $S/calls.log"
  reap; }

B1BODY=/srv/project/_l117_receipts/icons-r5f-window-20261211/stand-records/run/arms/B1/disk.body.entries   # sha 9b7a8d5c...
sc_a1reload(){ # R5 F5 (green only): L117's real B1 body (APFS reload class) is admitted for A1 after the pending prior
  # hard stop, and refused for B1, whose own joined restart recorded no hard stop
  setup a1reload; printf '%s\n' "$PEND" >> "$T/lane/STAND-STATE.txt"; printf '%s\n' "$PEND" >> "$T/uvg/STAND-STATE.txt"
  chk "a1reload: the real L117 B1 body is the reviewed one (sha 9b7a8d5c)" "[ \"\$(sha $B1BODY | cut -c1-8)\" = 9b7a8d5c ]"
  { echo 'Timestamp               Ty Process[PID:TID]'; cat "$B1BODY"; } > "$S/guest/disklog"
  upto; run arm A1
  chk "a1reload: A1 passes the reload class with hardstop yes and publishes the receipt (BOOT PASS, the prior clearing cited)" "[ \$RC = 0 ] && grep -q '\"hardstop_before_boot\": \"yes\"' $K/arms/A1/disklog.json && both 'BOOT PASS arm=A1 ' && both 'prior clearing on record: '"
  run arm B1
  chk "a1reload: B1 (no hard stop in its own restart) refuses the same class: STOP before workload, no BOOT PASS" "[ \$RC = 4 ] && grep -q 'gx disklog' $K/L126.STOP && grep -q 'outside the reviewed VM 102 list' $K/arms/B1/disklog.json && [ ! -e $K/arms/B1/boot-pass.txt ] && [ \$(grep -c ' ssh burst1 ' $S/calls.log) = 1 ]"
  reap; }

# ---------------------------------------------------------------------------------------------------- R6 scenarios
sc_owntrig(){ # R6 F1: the owned watcher fires DURING ownership cleanup, after the last pre-stop check: at the systemd
  # query of the watcher unit right before its stop (owntrig.arm); its snapshot takes 4 s
  setup owntrig; upto; echo 4 > "$S/watch.snapshot_s"
  run arm A1 & local rp=$!
  waitfile "$K/arms/A1/MON.END" 200; echo 2 > "$S/journal.delay"
  local mp i; read -r mp _ < "$K/arms/A1/mon.pid"; for i in $(seq 300); do [ -d "/proc/$mp" ] || break; sleep 0.1; done
  touch "$S/owntrig.arm"; wait $rp; RC=$?
  chk "owntrig: the trigger came at the watcher query inside ownership cleanup and the arm stops (rc 4)" "[ \$RC = 4 ] && [ ! -e $S/owntrig.arm ] && [ -e $K/arms/A1/intx-watch/trigger.txt ] && grep -q -i 'trigger' $K/L126.STOP"
  dchk "owntrig: the watcher stayed alive through its snapshot (TRIGGERED present; the cleanup recorded FIRED and the drain)" "[ -e $K/arms/A1/intx-watch/TRIGGERED ] && grep -q 'DISPOSITION=FIRED_TERMINAL resumed; the complete terminal' $K/arms/A1/watch-stop.txt"
  reap
  # the same trigger with a 40 s snapshot: the drain bound is reached first; the partial snapshot and the result are kept
  setup owntrigx; upto; echo 40 > "$S/watch.snapshot_s"
  run arm A1 & rp=$!
  waitfile "$K/arms/A1/MON.END" 200; echo 2 > "$S/journal.delay"
  read -r mp _ < "$K/arms/A1/mon.pid"; for i in $(seq 300); do [ -d "/proc/$mp" ] || break; sleep 0.1; done
  touch "$S/owntrig.arm"; wait $rp; RC=$?
  chk "owntrigx: the trigger came inside ownership cleanup; the arm stops (rc 4); the snapshot did not finish" "[ \$RC = 4 ] && [ ! -e $S/owntrig.arm ] && [ -e $K/arms/A1/intx-watch/trigger.txt ] && [ ! -e $K/arms/A1/intx-watch/TRIGGERED ]"
  dchk "owntrigx: the drain bound was reached: the partial snapshot is kept and the actual cleanup result recorded (watch-stop, triage-snapshot)" "grep -q 'DISPOSITION=FIRED_PARTIAL resumed; drain bound [0-9]* s reached without the complete terminal (TRIGGERED absent): partial snapshot kept (.*trigger.txt' $K/arms/A1/watch-stop.txt && grep -q '^terminal: INCOMPLETE' $K/arms/A1/triage-snapshot.txt && grep -q '^cleanup: .*FIRED_PARTIAL' $K/arms/A1/triage-snapshot.txt"
  reap; }

rsline(){ grep -E 'RESTART_S=[0-9]+ .* ctl restart .*\[cap [0-9]+s m\]$' "$K/seq.log" | head -n 1; }
sc_slowpre(){ # R6 F2: a slow but successful pre-submit check (qm config and showcmd 31 s each): the restart's budget
  # is computed at submission; and when the minimum no longer fits after it, the restart is refused before the call
  setup slowpre; upto; echo $(( $(date +%s) + ER + TR + 600 )) > "$K/phase/deadline.new"; mv "$K/phase/deadline.new" "$K/phase/deadline"
  echo 31 > "$S/delay1.qm.config"; echo 31 > "$S/delay1.qm.showcmd"
  run arm A1; local l rs cap; l=$(rsline); rs=$(sed -n 's/.*RESTART_S=\([0-9]*\) .*/\1/p' <<<"$l"); cap=$(sed -n 's/.*\[cap \([0-9]*\)s m\]$/\1/p' <<<"$l")
  chk "slowpre: the pre-submit check took about 62 s and passed; the restart was submitted" "[ ! -e $S/delay1.qm.showcmd ] && grep -q '\"ok\": true' $K/arms/A1/tuple-presubmit.json && grep -q ' restart ' $S/ctl-calls.log && [ -n '$rs' ] && [ -n '$cap' ]"
  dchk "slowpre: the submitted RESTART_S (${rs:-?} s) fits the restart producer's time at submission (cap ${cap:-?} s - KG 6 s)" "[ '${rs:-0}' -le $(( ${cap:-6} - 6 )) ]"
  reap
  # slowmin: at the end of the check's first 31 s call the deadline drops to 80 s of work budget; the second 31 s call
  # leaves about 48 s at submission, below RESTART_S's minimum (harness RESTART_MIN_S) plus the 60 s allowance
  setup slowmin; upto
  echo 31 > "$S/delay1.qm.config"; echo 31 > "$S/delay1.qm.showcmd"
  printf 'if [ "${1:-}" = config ]; then echo $(( $(date +%%s) + %s )) > $DBL_K/phase/deadline.new && mv $DBL_K/phase/deadline.new $DBL_K/phase/deadline; rm -f $S/hook.qm; fi\n' "$(( ER + TR + 80 ))" > "$S/hook.qm"
  run arm A1
  chk "slowmin: the arm stops (rc 4) after a passed slow pre-submit check" "[ \$RC = 4 ] && grep -q '\"ok\": true' $K/arms/A1/tuple-presubmit.json"
  dchk "slowmin: the restart minimum no longer fits after the check: refused before the call (no restart call)" "! grep -q ' restart ' $S/ctl-calls.log && grep -q 'the restart needs' $K/L126.STOP"
  reap; }

sc_exitpub(){ # R6 F2: the exit publication at the budget edge (no arm ran: the no-restart branch); at s104a the
  # deadline drops to 100 s, below the 150 s of exit-step caps after pub
  setup exitpub; upto
  printf 'if [ "$OP" = state ]; then echo $(( $(date +%%s) + 100 )) > $K/phase/deadline.new && mv $K/phase/deadline.new $K/phase/deadline; rm -f $S/hook.ctl; fi\n' > "$S/hook.ctl"
  run exit
  chk "exitpub: the exit stops (rc 4) with the claim kept" "[ \$RC = 4 ] && [ \"\$(cat $T/lane/lock.state)\" = held ] && [ ! -e $S/hook.ctl ]"
  dchk "exitpub: the publication did not run inside the later exit steps' reserve (no exit handoff line; refused at pub)" "! grep -q 'INTx control exit handoff (exit attempt' $T/lane/STAND-STATE.txt && grep -q 'exit handoff could not be written .*(rc 125)' $K/L126.STOP"
  reap; }

sc_exitrec(){ # R6 F2: the restoration record at the budget edge: inside the check step (its qm status, after the panel
  # client pin) the deadline drops to 30 s, the caps of the steps after the record (release, ust, mark)
  setup exitrec; upto
  printf '[ "$OP" = pin-client ] && touch $S/exitrec.armed\n' > "$S/hook.ctl"
  printf 'if [ "$*" = "status 102" ] && [ -e $S/exitrec.armed ]; then echo $(( $(date +%%s) + 30 )) > $DBL_K/phase/deadline.new && mv $DBL_K/phase/deadline.new $DBL_K/phase/deadline; rm -f $S/exitrec.armed $S/hook.qm; fi\n' > "$S/hook.qm"
  run exit
  chk "exitrec: the deadline dropped inside the check step (after the panel client pin)" "[ ! -e $S/hook.qm ] && grep -q ' pin-client ' $S/ctl-calls.log"
  dchk "exitrec: the restoration record did not run inside the release/ust/mark reserve (STOP at it, claim kept, no record)" "[ \$RC = 4 ] && [ \"\$(cat $T/lane/lock.state)\" = held ] && ! grep -q 'INTx control restoration: ' $T/lane/STAND-STATE.txt && grep -q 'restoration record could not be written .*(rc 125)' $K/L126.STOP"
  reap; }

sc_exitfacts(){ # R6 F2: an exit refusal (a bound object changed) after the deadline: no direct facts, one record
  setup exitfacts; upto; echo $(( $(date +%s) - 5 )) > "$K/phase/deadline.new"; mv "$K/phase/deadline.new" "$K/phase/deadline"
  printf '# changed after S0 (harness)\n' >> "$K/bin/l125-stand.sh"
  run exit
  chk "exitfacts: the exit refuses (rc 3): a bound object changed" "[ \$RC = 3 ] && grep -q 'a bound object changed' $T/out-exit.txt"
  dchk "exitfacts: no direct facts after the deadline; one deadline-aware record (facts skipped)" "! grep -q '^FACTS ' $K/seq.log && [ \$(ls $K/phase/exit-remaining-*.txt | wc -l) = 1 ] && grep -q '^facts: skipped' $K/phase/exit-remaining-*.txt"
  reap; }

R5KLINE=$(sed -n 53p /srv/project/_l117_receipts/icons-r5k-window-20261211/w7-exit.out)   # L117 R5k's real 15:45:50Z W7 line
sc_a1onesided(){ # R6 F3: L117 R5k's real obligation (gl-arm64 STAND-STATE line 702; RID 154416Z, pre-stop boot
  # E7909CCD) is inherited; A1's receipt reaches only the lane handoff (the uvg handoff path is a directory meanwhile)
  setup a1onesided; printf '%s\n' "$R5KLINE" >> "$T/lane/STAND-STATE.txt"; printf '%s\n' "$R5KLINE" >> "$T/uvg/STAND-STATE.txt"
  upto; chk "a1onesided: S0 read the inherited obligation (RID 154416Z, boot E7909CCD) from both handoffs" "[ \$RC = 0 ] && grep -q 'restart-20261211T154416Z-1230148' $K/prior-pending.json && grep -q 'E7909CCD-3EDA-4B54-8958-D03CE351AC39' $K/prior-pending.json"
  mv "$T/uvg/STAND-STATE.txt" "$T/uvg/STAND-STATE.keep"; mkdir "$T/uvg/STAND-STATE.txt"
  run arm A1; local rc1=$RC
  rmdir "$T/uvg/STAND-STATE.txt"; mv "$T/uvg/STAND-STATE.keep" "$T/uvg/STAND-STATE.txt"
  chk "a1onesided: A1 passed its boot check; its receipt reached only the lane handoff; STOP before workload (rc 4)" "[ $rc1 = 4 ] && grep -q '^BOOT PASS arm=A1 ' $K/arms/A1/boot-pass.txt && grep -q 'A1 boot-check receipt' $T/lane/STAND-STATE.txt && ! grep -q 'A1 boot-check receipt' $T/uvg/STAND-STATE.txt && ! grep -q ' ssh burst1 ' $S/calls.log"
  run exit; chk "a1onesided: the guarded exit runs (rc 0, released)" "[ \$RC = 0 ] && [ \"\$(cat $T/lane/lock.state)\" = released ]"
  python3 -I "$K/bin/l126-mon.py" pending --ss "$T/lane/STAND-STATE.txt" --ss "$T/uvg/STAND-STATE.txt" --out "$T/pend-next.json" > /dev/null 2>&1
  dchk "a1onesided: the next S0 still reads the E7909CCD obligation (RID 154416Z) from both handoffs" "grep -q '\"pending\": true' $T/pend-next.json && grep -q 'restart-20261211T154416Z-1230148' $T/pend-next.json && grep -q 'E7909CCD-3EDA-4B54-8958-D03CE351AC39' $T/pend-next.json"
  reap; }

sc_pendunread(){ # R6 F3: the S0 pending record is unreadable after the claim (here: truncated JSON); the exit fails closed
  setup pendunread; upto; printf '{"ok": tru' > "$K/pp.new"; mv -f "$K/pp.new" "$K/prior-pending.json"
  run exit; chk "pendunread: the exit ran after the claim (rc $RC)" "[ -e $K/phase/claim.done ] && grep -q 'INTx control' $T/lane/STAND-STATE.txt"
  python3 -I "$K/bin/l126-mon.py" pending --ss "$T/lane/STAND-STATE.txt" --ss "$T/uvg/STAND-STATE.txt" --out "$T/pend-next.json" > /dev/null 2>&1
  dchk "pendunread: both handoffs carry a PENDING prior obligation UNKNOWN; the next S0's read cannot link it and fails closed" "grep -q 'prior obligation UNKNOWN.*PENDING BOOT CHECK' $T/lane/STAND-STATE.txt && grep -q 'prior obligation UNKNOWN.*PENDING BOOT CHECK' $T/uvg/STAND-STATE.txt && grep -q -e 'names no restart ID' -e 'without a restart ID' $T/pend-next.json"
  reap; }

# ---------------------------------------------------------------------------------------------------- R7 scenarios
sc_owntriglog(){ # R7 F1: a trigger during ownership cleanup that has only reached the watcher's log (the TRIGGER line;
  # trigger.txt 30 s later: watch.logonly_s widens the real microsecond window) when cleanup stops it
  setup owntriglog; upto; echo 30 > "$S/watch.logonly_s"; echo 4 > "$S/watch.snapshot_s"
  run arm A1 & local rp=$!
  waitfile "$K/arms/A1/MON.END" 200; echo 2 > "$S/journal.delay"
  local mp i; read -r mp _ < "$K/arms/A1/mon.pid"; for i in $(seq 300); do [ -d "/proc/$mp" ] || break; sleep 0.1; done
  touch "$S/owntrig.arm"; wait $rp; RC=$?
  chk "owntriglog: the trigger came inside ownership cleanup and reached only watch.log (no trigger.txt, no TRIGGERED, no marker)" "[ ! -e $S/owntrig.arm ] && grep -q -E '^[^ ]+ TRIGGER ' $K/arms/A1/intx-watch/watch.log && [ ! -e $K/arms/A1/intx-watch/trigger.txt ] && [ ! -e $K/arms/A1/intx-watch/TRIGGERED ] && [ ! -e $K/arms/A1/INTX-WATCH.marker ]"
  dchk "owntriglog: no arm credit: STOP (rc 4) carrying the cleanup disposition, no completion record, no score; the inventory names the logged trigger" "[ \$RC = 4 ] && grep -q 'no arm credit: watcher cleanup disposition FIRED_PARTIAL' $K/L126.STOP && [ ! -e $K/phase/arm-A1.done ] && [ ! -e $K/arms/A1/score.json ] && grep -q '^logged trigger lines: 1' $K/arms/A1/triage-snapshot.txt"
  reap; }

sc_pendunrid(){ # R7 F2: the inherited R5k obligation (RID 154416Z, boot E7909CCD) in both handoffs; the S0 record is
  # unreadable after the claim; A1's restart boots VM 102 and A1 stops (it cannot read the record); the exit's guarded
  # stop is CLEAN (ACPI shutdown, stop record not submitted): its handoff line is UNKNOWN plus a joined terminal RID
  setup pendunrid; printf '%s\n' "$R5KLINE" >> "$T/lane/STAND-STATE.txt"; printf '%s\n' "$R5KLINE" >> "$T/uvg/STAND-STATE.txt"
  upto; printf '{"ok": tru' > "$K/pp.new"; mv -f "$K/pp.new" "$K/prior-pending.json"
  run arm A1; local rc1=$RC; run exit; local rc2=$RC
  python3 -I "$K/bin/l126-mon.py" pending --ss "$T/lane/STAND-STATE.txt" --ss "$T/uvg/STAND-STATE.txt" --out "$T/pend-next.json" > /dev/null 2>&1; local rp=$?
  chk "pendunrid: A1 stopped after its restart (rc $rc1); the guarded exit ran clean (rc $rc2, released); both last lines are UNKNOWN + a joined exit terminal RID; the exit's join records the clean stop (stop record not submitted)" "[ $rc1 = 4 ] && [ $rc2 = 0 ] && [ \"\$(cat $T/lane/lock.state)\" = released ] && grep -q -x 'hard-stop: no (stop record: not submitted)' $K/phase/join-exit-*.txt && for f in $T/lane/STAND-STATE.txt $T/uvg/STAND-STATE.txt; do grep -E 'PENDING BOOT CHECK|no hard-stop obligation is pending' \$f | tail -n 1 | grep -q 'prior obligation UNKNOWN.*Exit VM 102 terminal: confirmed by the controller terminal line of restart-[0-9]\\{8\\}T[0-9]\\{6\\}Z-[0-9]* ' || exit 1; done"
  dchk "pendunrid: the next S0's read refuses the UNKNOWN obligation whatever RID the line names (rc $rp)" "[ $rp = 3 ] && grep -q 'names no restart ID' $T/pend-next.json"
  reap; }

sc_bootsleep(){ # R7 (W): the listener-free VM 102 display sleeps by itself ~50 s after boot (L117 R5l, journal
  # "display 0 asleep ... scanout disabled until the wake"): here it is off from the monitor's readiness on
  setup bootsleep; upto; run arm A1 & local rp=$!
  waitfile "$K/arms/A1/mon.ready" 60; echo off > "$S/display"; wait $rp; RC=$?
  chk "bootsleep: the display was asleep from readiness (the first journal edge after readiness is the self-sleep, off)" "[ \"\$(head -n 1 $K/arms/A1/display.tsv | cut -f2)\" = off ]"
  # R8 (b): on the owner's settings the display stays on until the forced sleep; asleep at the burst means the settings
  # are not in effect (whatever the boot read said): the endpoint check before the burst is a STOP, no guest action.
  # R11: the first endpoint ON read is now cycle 0's (c0-pre-frame, before gx sleep 0): the STOP comes there, before any
  # guest display action (no sleep0, uwake or burst call)
  dchk "bootsleep R8 (b) / R11: the endpoint OFF before cycle 0 is a STOP (rc 4) at c0-pre-frame, before any guest display action (no sleep0/uwake/burst call) and before burst1" "[ \$RC = 4 ] && grep -q 'c0-pre-frame' $K/L126.STOP && ! grep -q -E ' ssh (sleep0|wake0|uwake1b|dwake1|burst1) ' $S/calls.log && ! grep -q 'begin	burst1' $K/arms/A1/phases.tsv"
  reap; }

# ---------------------------------------------------------------------------------------------------- R8 scenarios
sc_sleepshot(){ # R8 (a): a capture during the sleep succeeds (fresh, valid, different from the wake capture): on this
  # stack a slept display disables the scanout, so the display did not sleep (an animated lock screen would also differ)
  setup sleepshot; echo shot-when-off > "$S/shot.mode"; upto; run arm A1
  chk "sleepshot: the sleep capture call returned a capture (ctl rc 0) after the sleep call" "grep -q 'shot A1-sleep1: ctl rc=0 png rc=0 \[ok\]' $K/l125.log && [ -s $K/run-A1-sleep1-half.png ]"
  dchk "sleepshot R8 (a): a successful sleep capture is a STOP (arm rc 4; the sleep step's rc 9 = the display did not sleep): no sleep credit, no wake evidence" "[ \$RC = 4 ] && grep -q 'shot A1-sleep1 .*the display did not sleep.*-> rc 9' $K/L126.STOP && [ ! -e $K/arms/A1/sleep1-frame.json ] && [ ! -e $K/arms/A1/wake1.ok ]"
  reap; }

sc_nojournal(){ # R8 (a): the endpoint reports OFF but the bound qdev-host's journal shows no asleep edge.  R11: from
  # the second asleep edge on (off@2): cycle 0's edge is logged, cycle 1's is not (c0nojournal covers cycle 0)
  setup nojournal; echo off@2 > "$S/display.nojournal"; upto; run arm A1
  chk "nojournal: the endpoint went OFF after the sleep call (no capture); the journal holds cycle 0's asleep edge only (R11: off@2)" "grep -q ' shot A1-sleep1' $S/ctl-calls.log && [ \"\$(cut -f2 $K/arms/A1/display.tsv 2>/dev/null | grep -c off)\" = 1 ]"
  dchk "nojournal R8 (a): no journal asleep edge after the sleep call is a STOP (rc 4, dedge off), before the sleep phase" "[ \$RC = 4 ] && grep -q 'dedge --armdir [^ ]* --state off' $K/L126.STOP && grep -q 'no journal display edge to off' $K/arms/A1/sleep1-edge.json && ! grep -q 'begin	sleep1' $K/arms/A1/phases.tsv"
  reap; }

sc_nowakeedge(){ # R8 (a): the wake: endpoint ON and a valid capture, but no journal awake edge after the wake call.
  # R11: from the second awake edge on (on@2): cycle 0's wake edge is logged, cycle 1's is not (c0nowake covers cycle 0)
  setup nowakeedge; echo on@2 > "$S/display.nojournal"; upto; run arm A1
  chk "nowakeedge: the wake capture was taken" "grep -q ' shot A1-wake1' $S/ctl-calls.log"
  dchk "nowakeedge R8 (a): no journal awake edge after the wake call is a STOP (rc 4, dedge on); no wake credit" "[ \$RC = 4 ] && grep -q 'dedge --armdir [^ ]* --state on' $K/L126.STOP && grep -q 'no journal display edge to on' $K/arms/A1/wake1-edge.json && [ ! -e $K/arms/A1/wake1.ok ]"
  reap; }

sc_repeatasleep(){ # R8 (d): the plugin's repeated asleep line (", already asleep") every 1 s while the display sleeps
  setup repeatasleep; touch "$S/display.repeat"; upto; run arm A1
  chk "repeatasleep: the arm completes (rc 0) and the journal carries repeated asleep lines inside sleep1" "[ \$RC = 0 ] && [ \"\$(cat $S/journal-*.txt | grep -c 'already asleep')\" -ge 2 ]"
  # R11: cycle 0 adds one real off/on pair before cycle 1's
  dchk "repeatasleep R8 (d): a repeated asleep line is no edge: sleep1 and sleep2 steady OFF with no transition; display.tsv holds the real edges only (R11: cycle 0's pair + the two cycles')" "python3 -I -c 'import json,sys; s=json.load(open(sys.argv[1]))[\"phases\"]; sys.exit(not all(s[n][\"display\"]=={\"begin\":\"off\",\"end\":\"off\",\"transitions\":[]} for n in (\"sleep1\",\"sleep2\")))' $K/arms/A1/score.json && [ \"\$(cut -f2 $K/arms/A1/display.tsv | paste -sd' ')\" = 'off on off on off on' ]"
  reap; }

sc_dset(){ # NAME VARIANT EXPECT [both]: R8 (b): the boot's settings read shows an owner setting missing: STOP before
  # workload.  R9: "both" = the R8 bytes refuse the variant as well (a plain check in the RED run, not a defect check)
  setup "$1"; cp "$D/guest-dset/$2" "$S/guest/dset"; upto; run arm A1
  chk "$1: the arm's boot checks passed (authenticated boot)" "grep -q '\"ok\": true' $K/arms/A1/guest-id.json && [ -s $K/arms/A1/boot-pass.txt ]"
  local ck=dchk; [ "${4:-}" = both ] && ck=chk
  $ck "$1 R8 (b): a missing owner setting ($3) is a STOP (rc 4) at the arm's boot, before any workload (no burst, no drv read)" "[ \$RC = 4 ] && grep -q 'gx dset' $K/L126.STOP && grep -q -- '$3' $K/arms/A1/guest-dset.json && grep -q '\"ok\": false' $K/arms/A1/guest-dset.json && ! grep -q -E ' ssh (drv|burst1) ' $S/calls.log"
  reap; }

# ---------------------------------------------------------------------------------------------------- R9 scenarios
sc_endframe(){ # R9 F1: the display read at burst1's end mark fails once (the stand-in's frame.fail, set when the burst1
  # guest call is seen): R8 logs it and goes on (later steps and workload run while its monitor waits up to 30 s for
  # the missing receipt before its closed-phase check); R9 STOPs at the mark
  setup endframe; upto; run arm A1 & local rp=$!
  waitcall ' ssh burst1 ' 120 && touch "$S/frame.fail"; wait $rp; RC=$?
  chk "endframe: the failed read was burst1's end-mark read (the stand-in consumed frame.fail; disp-burst1-end.json is the failed record)" "[ ! -e $S/frame.fail ] && grep -q '\"ok\": false' $K/arms/A1/disp-burst1-end.json && grep -q 'frame.fail' $K/arms/A1/disp-burst1-end.json && cut -f1,2 $K/arms/A1/phases.tsv | grep -qx 'end.burst1'"
  dchk "endframe R9 F1: a failed display read at burst1's end mark is a STOP (rc 4) naming the read, before the next step: no idle1 mark, no later guest call (sleep1, wake1, burst2)" "[ \$RC = 4 ] && grep -q 'display read at the end mark of burst1 failed' $K/L126.STOP && ! grep -q idle1 $K/arms/A1/phases.tsv && ! grep -q -E ' ssh (sleep1|wake1|burst2) ' $S/calls.log"
  reap; }

# ---------------------------------------------------------------------------------------------------- R10 scenarios (C1)
C1T(){ cat "$T/out-arm-A1.txt" "$K/seq.log" 2>/dev/null; }
sc_c1silent(){ # R10 C1: the R9 window's A1 boot-journal shape: the INTx-only init line and raise lines, no route line
  setup c1silent; upto; touch "$S/route.silent"; run arm A1
  local J; J=$(ls "$K"/arms/A1/journal-pid*-boot.txt 2>/dev/null | head -n 1)
  chk "c1silent: the bound PID's boot journal has the INTx-only init line and raise_irq intx lines and no route line" "[ -n '$J' ] && grep -q -F 'intx_init OK, INTA# level (irq=intx, no MSI capability)' '$J' && grep -q -E 'raise_irq #[0-9]+: intx asserts=' '$J' && ! grep -q 'now triggers' '$J'"
  dchk "c1silent R10 C1: A1 passes C1 on the init and raise lines and its ready heartbeat (c1-route.n: init=1, raise>=1, intid=37, a failure-free hb) and completes (rc 0)" "[ \$RC = 0 ] && grep -q -E '^init=1 raise=[1-9][0-9]* intid=37 hb=\[[^ ]+ hb irqs=[0-9]+ dropped=[0-9]+ intx_fail_total=0 intx_fail_open=0 ' $K/arms/A1/c1-route.n"
  reap; }
sc_c1noraise(){ # R10 C1: the init and route lines but no raise_irq line (the stand-in's raise.stop from the start)
  setup c1noraise; upto; touch "$S/raise.stop"; run arm A1
  dchk "c1noraise R10 C1: no INTx raise line of the bound PID is a STOP (rc 4) at the C1 step, before any guest step (no c1-route.n, no gx keyseen)" "[ \$RC = 4 ] && grep -q -F ' c1 ' $K/L126.STOP && C1T | grep -q 'C1: no INTx raise line of qdev-host' && [ ! -e $K/arms/A1/c1-route.n ] && ! grep -q 'gx keyseen' $K/seq.log"
  reap; }
sc_c1init(){ # R10 C1: no init line (init.silent) or the auto-mode init line (init.mode auto, not INTx-only)
  local v; for v in silent auto; do setup c1init-$v; upto
    if [ $v = silent ]; then touch "$S/init.silent"; else echo auto > "$S/init.mode"; fi; run arm A1
    dchk "c1init-$v R10 C1: without the INTx-only init line of the bound PID the arm STOPs (rc 4) at the C1 step (no c1-route.n, no gx keyseen)" "[ \$RC = 4 ] && grep -q -F ' c1 ' $K/L126.STOP && C1T | grep -q 'C1: no INTx-only init line of qdev-host' && [ ! -e $K/arms/A1/c1-route.n ] && ! grep -q 'gx keyseen' $K/seq.log"
    reap; done; }

# ---------------------------------------------------------------------------------------------------- R11 scenarios (halt)
hclean(){ # ARMDIR TAG: a CLEAN halt record (TAG.txt) of the arm's BOOT PASS boot, and the controller's halted <its epoch>
  local d=$1 f=$1/$2.txt b e; b=$(sed -n 's/^BOOT PASS arm=[A-Z0-9]* bootuuid=\([^ ]*\) .*/\1/p' "$d/boot-pass.txt"); [ -n "$b" ] || return 1
  grep -q -E "^halt=CLEAN arm=${d##*/} mode=(arm|exit) bootuuid=$b requested=[0-9]+ reply=\[scheduled\] stopped_after_s=[0-9]+ cleanup=yes restaged=absent " "$f" || return 1
  e=$(sed -n 's/.* requested=\([0-9]*\) .*/\1/p' "$f"); grep -q -E " halted $e\$" "$S/ctl-calls.log"; }
jn(){ ls "$K"/phase/join-$1-*[0-9].txt 2>/dev/null | tail -n 1; }      # the newest join of arm-B1 / exit
pwonly(){ # the password reached the guest double on stdin only (never in argv) and is in no file but guest.pw
  grep -q -x 'stdin=pw' "$S/halt-stdin.log" && ! grep -q -x -e 'stdin=other' -e 'argv=pw' "$S/halt-stdin.log" \
    && ! grep -r -l -F -- "$PWSECRET" "$K" "$T"/out-* "$S/calls.log" "$S/ctl-calls.log" 2>/dev/null | grep -v -x "$K/guest.pw" | grep -q .; }
sc_haltclean(){ # R11: the stand's ACPI behaviour (restart.hardstop: the request expires) and a guest that halts when asked:
  # A1, then B1 (A1's checked boot halted first), then the exit (B1's checked boot halted first)
  setup haltclean; touch "$S/halt.clean" "$S/restart.hardstop"; upto; run arm A1; R1=$RC; run arm B1; R2=$RC; run exit; R3=$RC
  chk "haltclean: A1, B1 and the exit rc 0" "[ $R1 = 0 ] && [ $R2 = 0 ] && [ $R3 = 0 ]"
  dchk "haltclean R11: A1's checked boot (its BOOT PASS UUID) halted from inside before B1's restart: halt=CLEAN mode=arm, reply scheduled, cleanup seen, re-staged absent by the controller's halted <request epoch>" "hclean $K/arms/A1 halt"
  dchk "haltclean R11: B1's restart took the stopped branch (stop record not submitted, hard-stop no, no ACPI request, no pre-read) and B1's BOOT PASS has hardstop=no" "J=\$(jn arm-B1) && grep -q -x 'stop record: \[not submitted\]' \$J && grep -q '^hard-stop: no' \$J && grep -q '^ACPI request: none (no running branch)' \$J && grep -q '^no running branch' \$J && ! grep -q 'pre-read attached' \$J && grep -q ' hardstop=no ' $K/arms/B1/boot-pass.txt"
  dchk "haltclean R11: the exit halted B1's checked boot (CLEAN, mode exit) and its guarded stop took the stopped branch: hard-stop no, 'no hard-stop obligation is pending' in both handoffs, no PENDING BOOT CHECK" "f=\$(ls $K/arms/B1/halt-exit-*.txt) && hclean $K/arms/B1 \$(basename \$f .txt) && J=\$(jn exit) && grep -q '^hard-stop: no' \$J && both 'no hard-stop obligation is pending' && ! SS | grep -q 'PENDING BOOT CHECK'"
  # a dchk: on the R10 bytes (RED) no halt call is sent, so no password reaches the guest at all
  dchk "haltclean R11: the password reached the guest double only on stdin (never in argv) and is in no record, log or output but guest.pw" "pwonly"
  reap; }
sc_haltfb(){ # R11: the halt is scheduled but VM 102 does not stop within HALT_S: a recorded FALLBACK, then R9's path
  setup haltfb; touch "$S/restart.hardstop"; upto; run arm A1; run arm B1; R2=$RC
  dchk "haltfb R11: A1's halt is a recorded FALLBACK (not stopped within 5 s, reply scheduled; no halted call); B1 then took R9's path (pre-read attached, ACPI expired, qm stop: hard-stop yes) and completed (rc 0)" "[ \$R2 = 0 ] && grep -q '^halt=FALLBACK arm=A1 mode=arm .*reason=\[VM 102 \[status: running\] not stopped within 5 s of the halt request (scheduled)\]' $K/arms/A1/halt.txt && ! grep -q ' halted ' $S/ctl-calls.log && J=\$(jn arm-B1) && grep -q '^pre-read attached and compared' \$J && grep -q '^hard-stop: yes' \$J"
  reap; }
sc_haltboot(){ # R11 arm mode: the guest reports another running boot: a STOP at B1's halt step, nothing scheduled
  setup haltboot; upto; run arm A1; touch "$S/halt.otherboot"; run arm B1
  dchk "haltboot R11: another running boot is a STOP (rc 4) at B1's halt step ('is not the arm's checked boot'), nothing scheduled, no halted call, no second restart, VM 102 still running" "[ \$RC = 4 ] && grep -q -F 'ghalt] -> rc 4' $K/L126.STOP && grep -q \"is not the arm's checked boot\" $T/out-arm-B1.txt && ! grep -q 'op halt-scheduled' $K/arms/A1/g/halt.payload && ! grep -q ' halted ' $S/ctl-calls.log && [ \$(grep -c ' restart ' $S/ctl-calls.log) = 1 ] && [ \"\$(qm status 102)\" = 'status: running' ]"
  reap; }
sc_haltnopw(){ # R11: no guest.pw: arm mode REFUSE (a STOP), nothing sent; exit mode: a recorded FALLBACK, R9's guarded stop
  setup haltnopw; upto; run arm A1; rm -f "$K/guest.pw"; run arm B1; R2=$RC; run exit; R3=$RC
  dchk "haltnopw R11: arm mode without guest.pw is a STOP (rc 4) at the halt step with no halt call sent; the exit's halt is a FALLBACK ('guest.pw missing') and the exit completes (rc 0) by R9's guarded stop" "[ \$R2 = 4 ] && grep -q 'REFUSE ghalt: .*guest.pw missing' $T/out-arm-B1.txt && ! grep -q ' ssh halt' $S/calls.log && [ \$R3 = 0 ] && grep -q '^halt=FALLBACK arm=A1 mode=exit .*guest.pw missing' $K/arms/A1/halt-exit-*.txt"
  reap; }
sc_haltleave(){ # R11: VM 102 stops but its 102-gpu0r stays: not re-stageable: a STOP, no halted call, no restart
  setup haltleave; touch "$S/halt.clean" "$S/halt.leave"; upto; run arm A1; run arm B1
  dchk "haltleave R11: VM 102 stopped but its 102-gpu0r still runs: a STOP (rc 4) 'not re-stageable', no halted call, no second restart" "[ \$RC = 4 ] && grep -q 'not settled within 5 s: not re-stageable' $T/out-arm-B1.txt && ! grep -q ' halted ' $S/ctl-calls.log && [ \$(grep -c ' restart ' $S/ctl-calls.log) = 1 ]"
  reap; }
sc_haltkey(){ # R11 arm mode: the guest presents another host key at the halt: a STOP before anything is sent
  setup haltkey; upto; run arm A1; ssh-keygen -q -t ed25519 -N '' -C '' -f "$T/keys/other"; cut -d' ' -f1,2 "$T/keys/other.pub" > "$S/hostkey.line"; run arm B1
  dchk "haltkey R11: another presented host key is a STOP (rc 4) at the halt step before anything is sent (no ssh halt call)" "[ \$RC = 4 ] && grep -q 'presents a host key other than the pinned' $T/out-arm-B1.txt && ! grep -q ' ssh halt' $S/calls.log"
  reap; }
sc_haltearly(){ # R11 exit mode after an early STOP (the R10 window's shape: A1 STOPs at gx tboot, after gx id, before any
  # BOOT PASS or gstate sample): the exit halts the authenticated boot of gx id (guest-id.json) and takes the stopped branch
  setup haltearly; touch "$S/halt.clean" "$S/restart.hardstop"; upto; echo 1 > "$S/guest/tboot.rc"; run arm A1; R1=$RC; run exit; R3=$RC
  dchk "haltearly R11: A1 STOPs at gx tboot (no BOOT PASS, no gstate-boot.json); the exit halts gx id's boot (halt=CLEAN mode exit, bootuuid = guest-id.json boot_uuid), its guarded stop has hard-stop no and no PENDING BOOT CHECK; exit rc 0" "[ \$R1 = 4 ] && [ \$R3 = 0 ] && [ ! -e $K/arms/A1/boot-pass.txt ] && [ ! -e $K/arms/A1/gstate-boot.json ] && f=\$(ls $K/arms/A1/halt-exit-*.txt) && b=\$(python3 -I -c 'import json,sys; print(json.load(open(sys.argv[1]))[\"boot_uuid\"])' $K/arms/A1/guest-id.json) && grep -q \"^halt=CLEAN arm=A1 mode=exit bootuuid=\$b \" \$f && J=\$(jn exit) && grep -q '^hard-stop: no' \$J && both 'no hard-stop obligation is pending' && ! SS | grep -q 'PENDING BOOT CHECK'"
  reap; }
sc_haltbadpw(){ # R11 (consultation failure mode): a wrong guest password: sudo refuses, the reply is complete without the
  # scheduled line: an immediate FALLBACK (no HALT_S wait), then R9's path
  setup haltbadpw; touch "$S/halt.clean" "$S/restart.hardstop"; upto; run arm A1; printf 'another-secret' > "$S/pw.expect"; run arm B1; R2=$RC
  dchk "haltbadpw R11: a refused sudo (complete reply, END rc=1, no 'op halt-scheduled') is a FALLBACK at once (recorded within 3 s of the request, 'sudo refused?'), and B1 completes by R9's path (hard-stop yes)" "[ \$R2 = 0 ] && f=$K/arms/A1/halt.txt && grep -q '^halt=FALLBACK arm=A1 mode=arm .*without .op halt-scheduled rc=0. (sudo refused?)' \$f && r=\$(sed -n 's/.* requested=\([0-9]*\) .*/\1/p' \$f) && a=\$(sed -n 's/.* at=\([0-9]*\)\$/\1/p' \$f) && [ \$(( a - r )) -le 3 ] && J=\$(jn arm-B1) && grep -q '^hard-stop: yes' \$J"
  reap; }
sc_haltcut(){ # R11 (consultation failure mode): the halt reply is cut before its END line (the halt was scheduled): the
  # stop wait decides: CLEAN with the reply recorded as unconfirmed
  setup haltcut; touch "$S/halt.clean" "$S/halt.cut" "$S/restart.hardstop"; upto; run arm A1; run arm B1; R2=$RC
  dchk "haltcut R11: a reply cut before END is unconfirmed, the stop wait finds VM 102 stopped: halt=CLEAN (reply incomplete ... unconfirmed), B1 takes the stopped branch (hard-stop no), rc 0" "[ \$R2 = 0 ] && grep -q '^halt=CLEAN arm=A1 mode=arm .* reply=\[reply incomplete (gssh rc 3; .*halt request unconfirmed\] .* cleanup=yes restaged=absent ' $K/arms/A1/halt.txt && J=\$(jn arm-B1) && grep -q '^hard-stop: no' \$J"
  reap; }
sc_resleep(){ # R11 (consultation H3): the woken display re-sleeps 4 s after each wake (L117 R5m A1: ~30 s); the recorded
  # user-activity wakes before each Burst's and pre-Sleep capture's ON read keep the gates; cycle 0's watch records it
  C_C0_WATCH_S=8 setup resleep; echo 4 > "$S/display.resleep_s"; upto; run arm A1
  dchk "resleep R11 (H3): with a display that re-sleeps 4 s after every wake, A1 completes (rc 0): gx uwake 1b/1s/2b/2s recorded before the ON reads, cycle 0's re-sleep watch recorded an off read" "[ \$RC = 0 ] && for t in 1b 1s 2b 2s; do grep -q -x \"L126-END uwake\$t rc=0\" $K/arms/A1/g/uwake\$t.payload || exit 1; done && grep -q -P '\toff\t' $K/arms/A1/c0-rewatch.tsv"
  reap; }
sc_listeners(){ # R11 (consultation H8) + REWORK 020817Z F1: a Display1 viewer attaches AFTER readiness (the initial
  # absence clean: listeners=0 until the monitor is ready): the durable panel STOP path, not the ordinary exit
  setup listeners; upto; run arm A1 & local rp=$!
  waitfile "$K/arms/A1/mon.ready" 60; local pre; pre=$(cat "$S/listeners" 2>/dev/null || echo absent); echo 1 > "$S/listeners"; wait $rp; local ra=$?
  # after the arm's own STOP triage: the exit's calls must be read-only (the refusal's read-only facts: mf-show and
  # qm status / systemctl is-active); anything else (a guest call, a controller stop/restart/lock-release/halted,
  # systemctl stop/start/restart, qm stop/shutdown) is a submission
  local nc; nc=$(grep -c '' "$S/ctl-calls.log"); local nsh; nsh=$(grep -c '' "$S/calls.log"); run exit; local rx=$RC
  cp -p "$T/out-exit.txt" "$T/out-exit-1.txt"; local ro_ctl='^[0-9.]+ (mf-show|stop-show|inventory|state|holders)( |$)'
  local ro_sh='^[0-9.]+ (qm (status|config) |systemctl (is-active|show|cat) |pvesm path )'
  chk "listeners: the viewer was attached after readiness (listeners [$pre] until mon.ready, then 1)" "[ '$pre' = absent ] || [ '$pre' = 0 ]"
  dchk "listeners R11 F1: listeners=1 after readiness is a monitor STOP (arm rc 4) AND the durable PANEL.STOP latch with the viewer reason, written before MON.STOP" "[ $ra = 4 ] && grep -q 'listeners=1: a Display1 viewer is attached' $K/arms/A1/MON.STOP && head -n 1 $K/PANEL.STOP | grep -q 'L126 arm A1 monitor: listeners=1: a Display1 viewer is attached' && [ \$(stat -c %Y $K/PANEL.STOP) -le \$(stat -c %Y $K/arms/A1/MON.STOP) ]"
  dchk "listeners R11 F1: exit then refuses (rc 3, PANEL.STOP), the claim stays held, and nothing is submitted: no ghalt (no ssh call at all, no halt record), no controller stop/restart/release (the exit's controller and host calls are read-only)" "[ $rx = 3 ] && grep -q 'REFUSE exit: .*PANEL.STOP exists' $T/out-exit-1.txt && [ \"\$(cat $T/lane/lock.state)\" = held ] && [ -s $K/lock.claim ] && ! grep -q ' ssh halt' $S/calls.log && ! ls $K/arms/A1/halt*.txt > /dev/null 2>&1 && ! tail -n +$(( nc + 1 )) $S/ctl-calls.log | grep -q -v -E '$ro_ctl' && ! tail -n +$(( nsh + 1 )) $S/calls.log | grep -q -v -E '$ro_sh'"
  # the sequence's own guard: were the PANEL.STOP write lost, the live-viewer MON.STOP alone still refuses exit
  if [ -e "$K/PANEL.STOP" ]; then mv "$K/PANEL.STOP" "$T/PANEL.STOP.moved-by-harness"; fi; run exit; local rx2=$RC
  dchk "listeners R11 F1 guard: with PANEL.STOP absent, the live-viewer MON.STOP still makes exit refuse (rc 3), the claim held, only read-only calls" "[ $rx2 = 3 ] && grep -q 'REFUSE exit: a live-viewer STOP in .*MON.STOP' $T/out-exit.txt && [ \"\$(cat $T/lane/lock.state)\" = held ] && ! tail -n +$(( nc + 1 )) $S/ctl-calls.log | grep -q -v -E '$ro_ctl' && ! tail -n +$(( nsh + 1 )) $S/calls.log | grep -q -v -E '$ro_sh'"
  reap; }
sc_listenersfail(){ # R11 REWORK 031607Z: the initial absence check clean, then ONE post-ready reply carries a viewer
  # AND an INTx STOP (intx_fail_total=1 listeners=1; the stand-in's atomic stats.both hook): the panel STOP path
  # (PANEL.STOP, MON.STOP starting with the viewer text, the C2a error kept), exit refuses, the claim held, nothing submitted
  setup listenersfail; upto; run arm A1 & local rp=$!
  waitfile "$K/arms/A1/mon.ready" 60; local pre; pre="$(cat "$S/listeners" 2>/dev/null || echo absent)/$(cat "$S/fail_total" 2>/dev/null || echo absent)"
  echo "1 1" > "$S/stats.both.tmp" && mv "$S/stats.both.tmp" "$S/stats.both"; wait $rp; local ra=$?
  local nc; nc=$(grep -c '' "$S/ctl-calls.log"); local nsh; nsh=$(grep -c '' "$S/calls.log"); run exit; local rx=$RC
  local ro_ctl='^[0-9.]+ (mf-show|stop-show|inventory|state|holders)( |$)'
  local ro_sh='^[0-9.]+ (qm (status|config) |systemctl (is-active|show|cat) |pvesm path )'
  chk "listenersfail: the initial absence check was clean (listeners/fail_total hooks [$pre] until mon.ready: absent = 0)" "[ '$pre' = absent/absent ]"
  dchk "listenersfail R11 031607Z: one reply with intx_fail_total=1 AND listeners=1 is the panel STOP (arm rc 4): PANEL.STOP names the viewer and keeps the C2a error, MON.STOP starts with the viewer text" "[ $ra = 4 ] && head -n 1 $K/PANEL.STOP | grep -q 'L126 arm A1 monitor: listeners=1: a Display1 viewer is attached (ruling condition 3); the same reply also: intx_fail_total=1 (C2a)' && grep -q -E '^[^ ]+ A1: listeners=1: a Display1 viewer is attached \(ruling condition 3\); the same reply also: intx_fail_total=1 \(C2a\)' $K/arms/A1/MON.STOP"
  dchk "listenersfail R11 031607Z: exit refuses (rc 3, PANEL.STOP), the claim stays held, no ghalt (no ssh halt, no halt record), no controller stop/restart/release (only read-only calls after the STOP)" "[ $rx = 3 ] && grep -q 'REFUSE exit: .*PANEL.STOP exists' $T/out-exit.txt && [ \"\$(cat $T/lane/lock.state)\" = held ] && [ -s $K/lock.claim ] && ! grep -q ' ssh halt' $S/calls.log && ! ls $K/arms/A1/halt*.txt > /dev/null 2>&1 && ! tail -n +$(( nc + 1 )) $S/ctl-calls.log | grep -q -v -E '$ro_ctl' && ! tail -n +$(( nsh + 1 )) $S/calls.log | grep -q -v -E '$ro_sh'"
  reap; }
sc_rtboot(){ # R11 REWORK 020817Z F2: the guest rebooted inside the same QEMU/qdev-host before the end of cycle 0: cycle 0's
  # display and journal evidence is positive (same host processes), the running boot is another one: STOP at cycle 0's
  # end (gx rt 0), before the first measured guest action (uwake1b, burst1) and before any phase mark
  setup rtboot; upto; echo 00000001-0000-4000-8000-000000000001 > "$S/guest/rt"; run arm A1
  # the scenario's precondition holds only for bytes that run cycle 0 (R11); on the R10 bytes (RED) it is not checked
  [ "$EXPECT" = red ] && echo "  [rtboot] RED: the cycle-0 precondition is not applicable (R10 runs no cycle 0)" || chk "rtboot: cycle 0's evidence was positive on the same host processes (sleep0/wake0 OFF/ON reads and journal edges ok, the re-sleep watch recorded)" "for f in sleep0-frame sleep0-edge wake0-frame wake0-edge; do grep -q '\"ok\": true' $K/arms/A1/\$f.json || exit 1; done && [ -s $K/arms/A1/c0-rewatch.tsv ]"
  dchk "rtboot R11 REWORK F2: another running boot at cycle 0's end is a STOP (rc 4) at gx rt 0, before the first measured guest action (no uwake1b/burst1 call) and before any phase mark" "[ \$RC = 4 ] && grep -q 'gx rt 0' $K/L126.STOP && grep -q 'is not the arm.s authenticated boot' $T/out-arm-A1.txt && ! grep -q -E ' ssh (uwake1b|burst1) ' $S/calls.log && ! grep -q 'begin' $K/arms/A1/phases.tsv 2>/dev/null"
  reap; }
sc_rtboot1(){ # R11 (consultation H9): cycle 0's end reads the authenticated boot; at the first measured wake the guest
  # reports another boot (a panic reboot inside the same QEMU): STOP at wake 1, before the wake capture
  setup rtboot1; upto; echo 00000001-0000-4000-8000-000000000001 > "$S/guest/at.rt1"; run arm A1
  dchk "rtboot1 R11 (H9): gx rt 0 passes; gx rt 1 reading another boot is a STOP (rc 4) at wake 1, before the wake capture" "[ \$RC = 4 ] && grep -q '^ssh_rt_ms=[0-9]* bootuuid=' $K/arms/A1/c0-rt.txt && grep -q 'gx rt 1' $K/L126.STOP && grep -q 'is not the arm.s authenticated boot' $T/out-arm-A1.txt && [ ! -e $K/arms/A1/wake1-pre-frame.json ]"
  reap; }
sc_c0nojournal(){ # R11 P0: cycle 0's forced sleep shows no journal asleep edge (endpoint OFF): a STOP at cycle 0's
  # gate, before any measured phase (no burst1 phase, no uwake/burst call, no score credit)
  setup c0nojournal; echo off > "$S/display.nojournal"; upto; run arm A1
  dchk "c0nojournal R11 (P0): no journal asleep edge after gx sleep 0 is a STOP (rc 4, dedge off, sleep0-edge.json) before any measured phase" "[ \$RC = 4 ] && grep -q 'dedge --armdir [^ ]* --state off' $K/L126.STOP && grep -q 'no journal display edge to off' $K/arms/A1/sleep0-edge.json && [ ! -e $K/arms/A1/wake0-frame.json ] && ! grep -q -E ' ssh (wake0|uwake1b|burst1) ' $S/calls.log && ! grep -q 'begin	burst1' $K/arms/A1/phases.tsv"
  reap; }
sc_c0nowake(){ # R11 P0: cycle 0's wake shows no journal awake edge (endpoint ON): a STOP at cycle 0's wake gate, before
  # the re-sleep watch and any measured phase
  setup c0nowake; echo on > "$S/display.nojournal"; upto; run arm A1
  dchk "c0nowake R11 (P0): no journal awake edge after gx wake 0 is a STOP (rc 4, dedge on, wake0-edge.json) before the re-sleep watch and any measured phase" "[ \$RC = 4 ] && grep -q 'dedge --armdir [^ ]* --state on' $K/L126.STOP && grep -q 'no journal display edge to on' $K/arms/A1/wake0-edge.json && [ ! -e $K/arms/A1/c0-rewatch.tsv ] && ! grep -q -E ' ssh (uwake1b|burst1) ' $S/calls.log && ! grep -q 'begin	burst1' $K/arms/A1/phases.tsv"
  reap; }
sc_c4self(){ # R11 C4: the guest returns `log show`'s own record even for the R11 predicate (the double's log.selfalways)
  setup c4self; touch "$S/log.selfalways"; upto; run arm A1
  dchk "c4self R11: the tool's own record of the C4 query is returned (R11 predicate in its args) and dropped by the monitor: A1 rc 0, c4-boot.json ok with 0 matches and self_records 1" "[ \$RC = 0 ] && grep -q -F \"'--predicate' 'eventMessage CONTAINS \\\"Host command timeout\\\" AND NOT\" $K/arms/A1/g/tboot.body && python3 -I -c 'import json,sys; j=json.load(open(sys.argv[1])); sys.exit(0 if (j[\"ok\"], j[\"matches\"], j[\"self_records\"]) == (True, 0, 1) else 1)' $K/arms/A1/c4-boot.json"
  reap; }

# ---------------------------------------------------------------------------------------------------- R11c (addendum 5)
# (a) the stand's qdev-host restart rewrites VM 102's -readconfig tb/mem 102.cfg with identical bytes under a new inode
# (R11b: 275481 -> 275856, 275483 -> 638); the doubles' restart does not, so these scenarios do it between A1 and B1
cfgnew(){ local f; for f in "$T/cfg/tb/102.cfg" "$T/cfg/mem/102.cfg"; do cp "$f" "$f.new" && mv -f "$f.new" "$f" || return 1; done; }
sc_cfgrewrite(){ # (a): identical bytes, new inodes and mtimes after A1: B1 is submitted (R11b B1: "refs differs" STOP)
  setup cfgrewrite; upto; run arm A1; chk "cfgrewrite: arm A1 rc 0" '[ $RC = 0 ]'
  local i0 i1; i0=$(stat -c %i "$T/cfg/tb/102.cfg"); cfgnew; i1=$(stat -c %i "$T/cfg/tb/102.cfg")
  chk "cfgrewrite: the stand-in rewrite gave tb/102.cfg a new inode ($i0 -> $i1) with identical bytes" "[ $i0 != $i1 ] && [ \"\$(sha256sum < $T/cfg/tb/102.cfg | cut -c1-64)\" = \"\$(grep -o 'RC_TB=[^ ;]*' $K/bin/l126-seq.sh | sed 's/.*=//')\" ]"
  run arm B1
  dchk "cfgrewrite R11c (a): B1's pre-submit passes (no 'refs differs') and B1 is submitted and completes (rc 0, a second restart call)" "[ \$RC = 0 ] && ! grep -q 'refs differs' $K/arms/B1/tuple-presubmit.txt && [ \$(grep -c ' restart ' $S/ctl-calls.log) = 2 ]"
  reap; }
sc_cfgchange(){ # (a): a content change of tb/102.cfg after A1 still STOPs B1 before submission (the readconfig pin, which
  # tuple-pin checks first; the refs content comparison itself: tests/run-refcmp.py)
  setup cfgchange; upto; run arm A1; chk "cfgchange: arm A1 rc 0" '[ $RC = 0 ]'
  printf '# one more line\n' >> "$T/cfg/tb/102.cfg"; run arm B1
  chk "cfgchange R11c (a): B1 stops (rc 4) in the pre-submit check (readconfig pin of tb/102.cfg) and is never submitted (one restart call: A1's)" "[ \$RC = 4 ] && grep -q 'FAIL: readconfig pin $T/cfg/tb/102.cfg' $K/arms/B1/tuple-presubmit.txt && [ \$(grep -c ' restart ' $S/ctl-calls.log) = 1 ]"
  reap; }
# (b) the procinv mid-exit race, injected by doubles-r11/race-hook.sh in the real controller's outcome shapes
race(){ # OP COUNT [KIND]: arm the hook
  cp "$D/race-hook.sh" "$S/hook.ctl"; echo "$2" > "$S/race.$1"; [ -z "${3:-}" ] || echo "$3" > "$S/race.$1.kind"; }
ops(){ awk '{print $2}' "$S/ctl-calls.log" | paste -sd' '; }   # the op sequence of the controller calls and injections
sc_invrace1(){ # (b): the race once in A1's restart: one re-check inventory, the restart once more, A1 completes
  setup invrace1; upto; race restart 1; run arm A1
  dchk "invrace1 R11c (b): rc 2 (race) then a complete re-check: A1 rc 0; calls ... restart RACE inventory restart ...; the re-check file holds END rc=0" "[ \$RC = 0 ] && ops | grep -q -E 'restart RACE inventory restart( |\$)' && grep -q -x 'END rc=0' $K/ctl-recheck-restart-*.txt"
  reap; }
sc_invrace2(){ # (b): the race twice: one re-check, one re-run, then the second race refuses as today
  setup invrace2; upto; race restart 2; run arm A1
  chk "invrace2 R11c (b): rc 2 twice: A1 stops (rc 4); no third restart call" "[ \$RC = 4 ] && [ \$(grep -c ' restart ' $S/ctl-calls.log) -le 2 ]"
  dchk "invrace2 R11c (b): exactly restart RACE inventory restart RACE, then no further restart" "ops | grep -q -E 'restart RACE inventory restart RACE( |\$)' && [ \$(grep -c ' restart ' $S/ctl-calls.log) = 2 ]"
  reap; }
sc_invother(){ # (b): another reason (EACCES) or another rc (3): refused as today, no re-check, no re-run
  setup invother; upto; race restart 1 eacces; run arm A1
  chk "invother R11c (b): another reason (Errno 13): A1 stops (rc 4) after one restart call, no re-check inventory" "[ \$RC = 4 ] && [ \$(grep -c ' restart ' $S/ctl-calls.log) = 1 ] && ! ls $K/ctl-recheck-* > /dev/null 2>&1"
  reap
  setup invrc3; upto; race restart 1 rc3; run arm A1
  chk "invother R11c (b): the race text with rc 3: A1 stops (rc 4) after one restart call, no re-check inventory" "[ \$RC = 4 ] && [ \$(grep -c ' restart ' $S/ctl-calls.log) = 1 ] && ! ls $K/ctl-recheck-* > /dev/null 2>&1"
  reap; }
sc_invreinv(){ # (b): the race, then the re-check inventory is itself incomplete: refused, no re-run
  setup invreinv; upto; race restart 1; touch "$S/race.chain"; run arm A1
  chk "invreinv R11c (b): A1 stops (rc 4) with one restart call" "[ \$RC = 4 ] && [ \$(grep -c ' restart ' $S/ctl-calls.log) = 1 ]"
  dchk "invreinv R11c (b): restart RACE inventory RACE (the re-check ran and was incomplete), no second restart" "ops | grep -q -E 'restart RACE inventory RACE( |\$)'"
  reap; }
sc_invstate(){ # (b): `state` NOT KNOWN from the race (no status sent): one re-check, state once more, A1 completes
  setup invstate; upto; race state 1 state; run arm A1
  dchk "invstate R11c (b): state NOT KNOWN (race) then a complete re-check: A1 rc 0; calls ... state RACE inventory state ..." "[ \$RC = 0 ] && ops | grep -q -E 'state RACE inventory state( |\$)'"
  reap; }
sc_invinv(){ # (b): the `inventory` op itself in the race (S0's inventory step): it runs once more; only that output is returned
  setup invinv; race inventory 1 inv; run s0
  dchk "invinv R11c (b): S0 rc 0; inventory RACE inventory; the first output kept aside (ctl-first-inventory-*, END rc=2)" "[ \$RC = 0 ] && ops | grep -q -E 'inventory RACE inventory( |\$)' && grep -q -x 'END rc=2' $K/ctl-first-inventory-*.txt"
  reap; }

SHAPE0=$SHAPE
SCEN=("$@"); [ ${#SCEN[@]} = 0 ] && SCEN=(green cfgrewrite cfgchange invrace1 invrace2 invother invreinv invstate invinv foreign ownstop reinv inject sleep partial budget guestbind \
  mondeath nestedssh earlytrig burstfail heldclaim reloadfail exitretry reserveedge priorpend pendagree exithard rtslow realshape altvol rcdrive hookchain \
  monkill9 endtrig cutalive relfail drift joinfail a1review a1reload \
  owntrig slowpre exitpub exitrec exitfacts a1onesided pendunread \
  owntriglog pendunrid bootsleep \
  sleepshot nojournal nowakeedge repeatasleep dset endframe dset9 \
  c1silent c1noraise c1init \
  haltclean haltfb haltboot haltnopw haltleave haltkey haltearly haltbadpw haltcut c4self resleep listeners rtboot \
  c0nojournal c0nowake rtboot1 listenersfail)
for s in "${SCEN[@]}"; do case $s in
  inject) sc_inject trigger 'echo 5 > $S/watch.snapshot_s; touch $S/watch.fire' 'trigger.txt' 15
          sc_inject jeof 'p=$(read -r m _ < $K/arms/A1/mon.pid; pgrep -P $m -x tail); kill $p' 'journal follower ended'
          sc_inject panic 'kill -USR1 $(cat $S/qemu.pid)' 'panic text on the serial console'
          sc_inject omit 'echo intx_fail_total > $S/stats.omit' 'stats lacks';;
  sleep) sc_sleep sleepfail 'echo fail-sleep > $S/shot.mode; echo on > $S/display; touch $S/display.stuck' 'frame'
         sc_sleep samecap 'echo same > $S/shot.mode' 'did not sleep.*-> rc 9'     # R8 (a): no cmp; a sleep capture = STOP (rc 9)
         sc_sleep badwake 'echo garbage > $S/shot.mode' 'pngok'
         sc_sleep wsfind 'printf "DIR /Library/Logs/DiagnosticReports present\nFINDRC /Library/Logs/DiagnosticReports 1\nDIR /Users/dima/Library/Logs/DiagnosticReports absent\n" > $S/guest/wsrep' 'gx wsrep'
         sc_sleep rtfail 'echo 1 > $S/guest/rt.rc' 'gx rt';;
  dset) sc_dset dsetsleep sleep10 'idle display sleep is not off'
        sc_dset dsetidle idlenone 'idleTime is not 0'
        sc_dset dsetlock locked 'screen_locked yes';;
  dset9) sc_dset dsetklock klock 'screen_locked yes'                 # R9 F2: the kernel's IOConsoleLocked Yes, key absent
         sc_dset dsetcross crossed 'parse=bad:dict'                   # R9 F2: Codex 203149Z body 1 (crossed closers)
         sc_dset dsetspace spaceuser 'screen_locked unknown' both;;   # R9 F2: Codex 203149Z body 2 ("dima ")
  *) "sc_$s";;
esac; done
echo "SUMMARY pass=$pass fail=$fail (temp $TOP kept)"
[ $fail = 0 ]
