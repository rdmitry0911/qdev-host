#!/bin/bash
# archive-r10.sh - L126 R10 window (arm A1 STOP 23:18:45Z at C4 tboot: the query's own `log` record; exit rc 0
# 23:22:15Z with a hard stop after the ACPI request expired): move this attempt's records out of K and out of IN, by exact
# names, with manifests (coordinator decision 2026-12-11).  Laptop, root, one call (ssh ... bash -s < this file).
# The same steps as window-r9-20261211/archive-attempt2.sh (24e3ca8b); only the names differ.  Removes nothing; mv -n
# only; refuses before any move unless the exit is done, the stand released, no L126 process alive and the listings are
# exactly the names below.  The pending boot check lives in the STAND-STATE files (not moved).
set -u
K=/root/uvg/l126; IN=/root/uvg/l126-in/r10
KE=(102.stage 104.line 104.pin 62-s0.conf 63-A.conf 63-A.diff 63-B.conf 63-B.diff 63-files.sha L126.STOP arms ask.tmp
    callers.txt card2-baseline.txt client-copies.txt client-shas.txt current-run cutover-unit.txt exit-inventory.txt
    exit-mf-20261211T232031Z-1579588.txt exit-unit-20261211T232031Z-1579588.txt guest.hostkey.pin guest.id
    guest.known_hosts holders-s0.txt inventory-231115.219833501.txt inventory-231116.422372425.txt
    inventory-231125.404458981.txt inventory-231126.300196168.txt inventory-231207.354607176.txt
    inventory-231210.848905449.txt inventory-231218.895930135.txt inventory-231222.875746361.txt
    inventory-231223.070589453.txt inventory-231635.063647711.txt inventory-231850.492143670.txt
    inventory-231851.084492006.txt inventory-232032.591724127.txt inventory-232034.751267052.txt
    inventory-232034.993620870.txt inventory-232209.102832011.txt inventory-232210.712151262.txt
    inventory-232211.631657939.txt inventory-232213.603517911.txt l125.log op.lock panelctl.pin phase
    precheck-20261211T231127Z-1558756 precheck-20261211T231151Z-1559780 prior-pending.json restart102.sha runs
    s0-102-sha.txt s0-bound.sha s0-serial.txt s0-tuple.json s0-tuple.txt s0.txt seat.pin seq.log state.log units-now.txt
    units-s0.txt)
IE=(params run-A1.out run-A1.rc run-cutover.out run-cutover.rc run-exit.out run-exit.rc run-s1.out run-s1.rc s0-r10.out)
PINS="415b4dd322b39eda1871a6bab263b8c6ac675365d4de54f5f5e7f699a0d3767d  l126-seq.sh
57a8282d62fd67161c824362b85e6c9c69f490fa2166d9259bac39d674b46eea  l126-mon.py
086b140a34073acaebb25c22b75c27728e51e7788af416cc1fc5877d0944aa04  l125-stand.sh
f0bd97456307dcf080e4217f987cce9915173385b9a93df95fa139817f2e6db1  l125-procinv.py
0f204fb98344e7221a4b05cf61a1fdce42a2380b6b00c2e269e5b8473900b0a1  l126-s0-r10.sh
487448246dbccc0b2bfe60045a883a98c54e9c3d5c92cbf33af8496b83623dfc  l126-params-r9.sh"
refuse(){ echo "REFUSE: $*; nothing moved"; exit 9; }
echo "ARCHIVE-R10 $(date -u +%FT%TZ) on $(hostname)"
P=$(ps -eo pid,args | grep -e '[/]root/uvg/l126/bin/'); [ -z "$P" ] || refuse "an L126 process is alive: $P"
[ -e $K/phase/exit.done ] && [ "$(cat /root/gl-arm64-lane/lock.state)" = released ] && [ ! -e /root/gl-arm64-lane/lock.owner ] \
  && [ "$(qm status 102)" = "status: stopped" ] || refuse "the exit is not done or the stand is not released"
X=$(cd $K && find . -mindepth 1 -maxdepth 1 ! -name bin ! -name params ! -name 'archive-*' -printf '%P\n' | LC_ALL=C sort)
[ "$X" = "$(printf '%s\n' "${KE[@]}" | LC_ALL=C sort)" ] || refuse "K's listing is not the recorded set: [$(printf '%s' "$X" | paste -sd' ')]"
Y=$(cd $IN && find . -mindepth 1 -maxdepth 1 -printf '%P\n' | LC_ALL=C sort)
[ "$Y" = "$( { printf '%s\n' "${IE[@]}"; printf '%s\n' "$PINS" | awk '{print $2}'; } | LC_ALL=C sort)" ] || refuse "IN's listing is not the recorded set: [$(printf '%s' "$Y" | paste -sd' ')]"
(cd $IN && printf '%s\n' "$PINS" | sha256sum -c --strict --quiet -) || refuse "a staged file in $IN is not at its pin"
A=$K/archive-r10-attempt1-$(date -u +%Y%m%dT%H%M%SZ)
[ ! -e "$A" ] && mkdir -m 0700 "$A" && mkdir -m 0700 "$A/in-r10" || refuse "cannot create $A"
(cd $K && find "${KE[@]}" -type f -print0 | xargs -0 -r sha256sum) > "$A/MANIFEST.sha256" || { echo "MANIFEST FAIL (nothing moved; $A left empty)"; exit 9; }
(cd $K && find "${KE[@]}" -type l -printf '%p -> %l\n') > "$A/SYMLINKS.txt"
(cd $IN && sha256sum "${IE[@]}") > "$A/in-r10/MANIFEST.sha256" || { echo "IN MANIFEST FAIL (nothing moved)"; exit 9; }
(cd $K && mv -n -- "${KE[@]}" "$A/") || { echo "MOVE FAIL K (partial: see $A)"; exit 9; }
(cd $IN && mv -n -- "${IE[@]}" "$A/in-r10/") || { echo "MOVE FAIL IN (partial: see $A/in-r10)"; exit 9; }
(cd "$A" && sha256sum -c --quiet MANIFEST.sha256) && (cd "$A/in-r10" && sha256sum -c --quiet MANIFEST.sha256) || { echo "VERIFY FAIL"; exit 9; }
echo "archived: K ${#KE[@]} entries ($(grep -c '' $A/MANIFEST.sha256) files, $(grep -c '' $A/SYMLINKS.txt) symlinks) and IN ${#IE[@]} files into $A; manifests verified"
echo "K now: $(cd $K && find . -mindepth 1 -maxdepth 1 -printf '%P ')"
echo "IN now: $(cd $IN && find . -mindepth 1 -maxdepth 1 -printf '%P ')"
(cd $IN && printf '%s\n' "$PINS" | sha256sum -c --strict --quiet -) && echo "IN: 6/6 pinned" || { echo "IN PIN FAIL after the move"; exit 9; }
echo "manifest sha $(sha256sum < $A/MANIFEST.sha256 | cut -c1-16) in-r10 $(sha256sum < $A/in-r10/MANIFEST.sha256 | cut -c1-16)"
echo "END $(date -u +%FT%TZ) rc=0"
