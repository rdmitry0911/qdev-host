#!/bin/bash
# archive-attempt2.sh - L126 R11 attempt 2 (GO-R11-A2-S1 b2d4ce1c: arm A1 STOP 07:52:50Z at the per-boot DISK LOG gate,
# 19 managedcorespotlightd sandbox-deny classes outside the reviewed VM 102 list, before any workload; exit rc 0
# 07:57:30Z with a CLEAN in-guest halt, no hard-stop obligation; guest.pw shredded 07:57:53Z): move this attempt's
# records out of K and out of IN, by exact names, with manifests (coordinator 2026-12-12 ~08:0xZ: "Archive attempt 2
# now by the attempt-1 script pattern (mv -n, manifests)").  Laptop, root, one call (ssh root@10.90.10.55 bash -s <
# this file).  The same steps as archive-attempt1.sh (2ad8bf2c, run 07:43:54Z rc 0); only the names differ (K listing
# read 2026-12-12T08:0xZ after the exit: 66 entries; IN: the same five phase-output names as attempt 1).
# Removes nothing; mv -n into a fresh directory only; guest.pw (absent now) stays outside the listing; IN/params stays
# in place at its pin; refuses before any move unless the exit is done, the stand released, VM 102 stopped, no L126
# process alive and the listings are exactly the names below; K and IN must be clear afterwards.
set -u
K=/root/uvg/l126; IN=/root/uvg/l126-in/r11
KE=(102.stage 104.line 104.pin 62-s0.conf 63-A.conf 63-A.diff 63-B.conf 63-B.diff 63-files.sha L126.STOP arms
    ask.tmp callers.txt card2-baseline.txt client-copies.txt client-shas.txt current-run cutover-unit.txt
    exit-inventory.txt exit-mf-20261212T075706Z-1918279.txt exit-unit-20261212T075706Z-1918279.txt
    guest.hostkey.pin guest.id guest.known_hosts holders-s0.txt inventory-074419.658963051.txt
    inventory-074420.531576540.txt inventory-074430.884166622.txt inventory-074431.786474828.txt
    inventory-074608.460182812.txt inventory-074611.572592681.txt inventory-074619.884290651.txt
    inventory-074623.984420875.txt inventory-074624.168050151.txt inventory-075036.023370098.txt
    inventory-075256.876664826.txt inventory-075257.201005452.txt inventory-075707.194864828.txt
    inventory-075721.831212379.txt inventory-075722.035279804.txt inventory-075722.929079311.txt
    inventory-075723.098200683.txt inventory-075724.094906616.txt inventory-075725.559475429.txt
    inventory-075726.464334693.txt inventory-075728.196031066.txt l125.log op.lock panelctl.pin phase
    precheck-20261212T074432Z-1896145 precheck-20261212T074555Z-1897514 prior-pending.json restart102.sha runs
    s0-102-sha.txt s0-bound.sha s0-serial.txt s0-tuple.json s0-tuple.txt s0.txt seat.pin seq.log state.log
    units-now.txt units-s0.txt)
IE=(arm-A1-r11.out cutover-r11.out exit-r11.out s0-r11.out s1-r11.out)
PINS="3865899683467f2e2f32c08e7c944dc38d818dbf2ee4869ef555ec6aac242ed3  l126-seq.sh
81cf303d2d581a3fda18c745b102712860283e840809120ac456d94f32110fdb  l126-mon.py
e13fa4c160f2b680331163d42c096ff915899cfdc5e23dc9c04c442a5a4bfbe9  l125-stand.sh
f0bd97456307dcf080e4217f987cce9915173385b9a93df95fa139817f2e6db1  l125-procinv.py
d1e62d2e1fb2fec75d330bfc278e8d1f9c506936880429feddd305cf3f4f2bea  l126-s0-r11.sh
487448246dbccc0b2bfe60045a883a98c54e9c3d5c92cbf33af8496b83623dfc  l126-params-r9.sh"
PARAMS="6001eca7ce4c816a7642b0f69c20d0cefe3758fc37c20149801a7ce5c5de7b2e  params"
refuse(){ echo "REFUSE: $*; nothing moved"; exit 9; }
echo "ARCHIVE-R11-ATTEMPT2 $(date -u +%FT%TZ) on $(hostname)"
P=$(ps -eo pid,args | grep -e '[/]root/uvg/l126/bin/'); [ -z "$P" ] || refuse "an L126 process is alive: $P"
[ -e $K/phase/exit.done ] && [ "$(cat /root/gl-arm64-lane/lock.state)" = released ] && [ ! -e /root/gl-arm64-lane/lock.owner ] \
  && [ "$(qm status 102)" = "status: stopped" ] || refuse "the exit is not done or the stand is not released"
X=$(cd $K && find . -mindepth 1 -maxdepth 1 ! -name bin ! -name params ! -name 'archive-*' ! -name guest.pw -printf '%P\n' | LC_ALL=C sort)
[ "$X" = "$(printf '%s\n' "${KE[@]}" | LC_ALL=C sort)" ] || refuse "K's listing is not the recorded set: [$(printf '%s' "$X" | paste -sd' ')]"
Y=$(cd $IN && find . -mindepth 1 -maxdepth 1 -printf '%P\n' | LC_ALL=C sort)
[ "$Y" = "$( { printf '%s\n' "${IE[@]}" params; printf '%s\n' "$PINS" | awk '{print $2}'; } | LC_ALL=C sort)" ] || refuse "IN's listing is not the recorded set: [$(printf '%s' "$Y" | paste -sd' ')]"
(cd $IN && printf '%s\n' "$PINS" "$PARAMS" | sha256sum -c --strict --quiet -) || refuse "a staged file or params in $IN is not at its pin"
A=$K/archive-r11-attempt2-$(date -u +%Y%m%dT%H%M%SZ)
[ ! -e "$A" ] && mkdir -m 0700 "$A" && mkdir -m 0700 "$A/in-r11" || refuse "cannot create $A"
(cd $K && find "${KE[@]}" -type f -print0 | xargs -0 -r sha256sum) > "$A/MANIFEST.sha256" || { echo "MANIFEST FAIL (nothing moved; $A left empty)"; exit 9; }
(cd $K && find "${KE[@]}" -type l -printf '%p -> %l\n') > "$A/SYMLINKS.txt"
(cd $IN && sha256sum "${IE[@]}") > "$A/in-r11/MANIFEST.sha256" || { echo "IN MANIFEST FAIL (nothing moved)"; exit 9; }
(cd $K && mv -n -- "${KE[@]}" "$A/") || { echo "MOVE FAIL K (partial: see $A)"; exit 9; }
(cd $IN && mv -n -- "${IE[@]}" "$A/in-r11/") || { echo "MOVE FAIL IN (partial: see $A/in-r11)"; exit 9; }
(cd "$A" && sha256sum -c --quiet MANIFEST.sha256) && (cd "$A/in-r11" && sha256sum -c --quiet MANIFEST.sha256) || { echo "VERIFY FAIL"; exit 9; }
echo "archived: K ${#KE[@]} entries ($(grep -c '' $A/MANIFEST.sha256) files, $(grep -c '' $A/SYMLINKS.txt) symlinks) and IN ${#IE[@]} files into $A; manifests verified"
R=$(cd $K && find . -mindepth 1 -maxdepth 1 ! -name bin ! -name params ! -name 'archive-*' ! -name guest.pw -printf '%P ')
[ -z "$R" ] || { echo "K NOT CLEAR after the move: [$R]"; exit 9; }
echo "K now: $(cd $K && find . -mindepth 1 -maxdepth 1 -printf '%P ')"
Z=$(cd $IN && find . -mindepth 1 -maxdepth 1 -printf '%P\n' | LC_ALL=C sort)
[ "$Z" = "$( { echo params; printf '%s\n' "$PINS" | awk '{print $2}'; } | LC_ALL=C sort)" ] || { echo "IN NOT CLEAR after the move: [$(printf '%s' "$Z" | paste -sd' ')]"; exit 9; }
echo "IN now: $(cd $IN && find . -mindepth 1 -maxdepth 1 -printf '%P ')"
(cd $IN && printf '%s\n' "$PINS" "$PARAMS" | sha256sum -c --strict --quiet -) && echo "IN: 6/6 pinned, params 6001eca7" || { echo "IN PIN FAIL after the move"; exit 9; }
echo "guest.pw (stat only): $(stat -c '%F %a %U:%G' $K/guest.pw 2>&1)"
echo "manifest sha $(sha256sum < $A/MANIFEST.sha256 | cut -c1-16) in-r11 $(sha256sum < $A/in-r11/MANIFEST.sha256 | cut -c1-16)"
echo "END $(date -u +%FT%TZ) rc=0"
