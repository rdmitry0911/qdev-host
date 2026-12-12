#!/bin/bash
# archive-attempt1.sh - L126 R11 attempt 1 (arm A1 PANEL.STOP 07:20:41Z, an owner QSM Direct console on VM 102
# Display1; coordinator recovery GO-R11-REC 7363b214 under ruling 073704Z part A: stop-clear 104 07:38:48Z, A1 MON.STOP
# kept as MON.STOP.viewer-20261212T072041Z, exit rc 0 07:39:25Z with a CLEAN in-guest halt, no hard-stop obligation):
# move this attempt's records out of K and out of IN, by exact names, with manifests (ruling 073704Z part B: "Archive
# attempt 1 by the filed exact-name, no-overwrite method with verified manifests").  Laptop, root, one call
# (ssh root@10.90.10.55 bash -s < this file).  The same steps as R9's archive-attempt2.sh (24e3ca8b); only these differ:
#   * the names (K and IN listings read 2026-12-12T07:4xZ after the exit; IN /root/uvg/l126-in/r11);
#   * $K/guest.pw (osxpve's fresh custody for attempt 2) is outside the listing: never read, moved or copied; stat only;
#   * $IN/params stays in place (ruling B: "the staged params pin 6001eca7", reused): pinned before and after, not moved;
#   * after the move, K must hold only bin/, params, archive-* and guest.pw, and IN only params + the six pins
#     (l126-s0-r11.sh l.47 and l.79-80 refuse otherwise), so a skipped move cannot pass silently.
# Removes nothing; mv -n into a fresh directory only; refuses before any move unless the exit is done, the stand
# released, VM 102 stopped, no L126 process alive and the listings are exactly the names below.
set -u
K=/root/uvg/l126; IN=/root/uvg/l126-in/r11
KE=(102.stage 104.line 104.pin 62-s0.conf 63-A.conf 63-A.diff 63-B.conf 63-B.diff 63-files.sha L126.STOP
    PANEL.STOP.cleared.20261212T073848Z arms ask.tmp callers.txt card2-baseline.txt client-copies.txt client-shas.txt
    current-run cutover-unit.txt exit-inventory.txt exit-mf-20261212T073859Z-1888771.txt
    exit-unit-20261212T073859Z-1888771.txt guest-drv.pin guest-irqs.pin guest-tools.pin guest.hostkey.pin guest.id
    guest.known_hosts holders-s0.txt inventory-070107.341534795.txt inventory-070108.217049552.txt
    inventory-070116.562168861.txt inventory-070117.476893472.txt inventory-070310.542655068.txt
    inventory-070313.905688535.txt inventory-070328.324554852.txt inventory-070332.159290885.txt
    inventory-070332.338395473.txt inventory-070744.476376734.txt inventory-072043.537499225.txt
    inventory-072043.869041236.txt inventory-073848.107630762.txt inventory-073848.630683479.txt
    inventory-073859.970991135.txt inventory-073916.789079661.txt inventory-073916.996629009.txt
    inventory-073917.929292942.txt inventory-073918.122029286.txt inventory-073919.173128709.txt
    inventory-073920.770470673.txt inventory-073921.672350467.txt inventory-073923.480066014.txt l125.log op.lock
    panelctl.pin phase precheck-20261212T070118Z-1830397 precheck-20261212T070241Z-1831674 prior-pending.json
    restart102.sha run-A1-pre-sleep1-half.png run-A1-wake1-half.png runs s0-102-sha.txt s0-bound.sha s0-serial.txt
    s0-tuple.json s0-tuple.txt s0.txt seat.pin seq.log shot-A1-pre-sleep1.out shot-A1-sleep1.out shot-A1-wake1.out
    state.log units-now.txt units-s0.txt)
IE=(arm-A1-r11.out cutover-r11.out exit-r11.out s0-r11.out s1-r11.out)
PINS="3865899683467f2e2f32c08e7c944dc38d818dbf2ee4869ef555ec6aac242ed3  l126-seq.sh
81cf303d2d581a3fda18c745b102712860283e840809120ac456d94f32110fdb  l126-mon.py
e13fa4c160f2b680331163d42c096ff915899cfdc5e23dc9c04c442a5a4bfbe9  l125-stand.sh
f0bd97456307dcf080e4217f987cce9915173385b9a93df95fa139817f2e6db1  l125-procinv.py
d1e62d2e1fb2fec75d330bfc278e8d1f9c506936880429feddd305cf3f4f2bea  l126-s0-r11.sh
487448246dbccc0b2bfe60045a883a98c54e9c3d5c92cbf33af8496b83623dfc  l126-params-r9.sh"
PARAMS="6001eca7ce4c816a7642b0f69c20d0cefe3758fc37c20149801a7ce5c5de7b2e  params"
refuse(){ echo "REFUSE: $*; nothing moved"; exit 9; }
echo "ARCHIVE-R11-ATTEMPT1 $(date -u +%FT%TZ) on $(hostname)"
P=$(ps -eo pid,args | grep -e '[/]root/uvg/l126/bin/'); [ -z "$P" ] || refuse "an L126 process is alive: $P"
[ -e $K/phase/exit.done ] && [ "$(cat /root/gl-arm64-lane/lock.state)" = released ] && [ ! -e /root/gl-arm64-lane/lock.owner ] \
  && [ "$(qm status 102)" = "status: stopped" ] || refuse "the exit is not done or the stand is not released"
X=$(cd $K && find . -mindepth 1 -maxdepth 1 ! -name bin ! -name params ! -name 'archive-*' ! -name guest.pw -printf '%P\n' | LC_ALL=C sort)
[ "$X" = "$(printf '%s\n' "${KE[@]}" | LC_ALL=C sort)" ] || refuse "K's listing is not the recorded set: [$(printf '%s' "$X" | paste -sd' ')]"
Y=$(cd $IN && find . -mindepth 1 -maxdepth 1 -printf '%P\n' | LC_ALL=C sort)
[ "$Y" = "$( { printf '%s\n' "${IE[@]}" params; printf '%s\n' "$PINS" | awk '{print $2}'; } | LC_ALL=C sort)" ] || refuse "IN's listing is not the recorded set: [$(printf '%s' "$Y" | paste -sd' ')]"
(cd $IN && printf '%s\n' "$PINS" "$PARAMS" | sha256sum -c --strict --quiet -) || refuse "a staged file or params in $IN is not at its pin"
A=$K/archive-r11-attempt1-$(date -u +%Y%m%dT%H%M%SZ)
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
echo "guest.pw (stat only): $(stat -c '%F %a %U:%G' $K/guest.pw 2>&1), $( [ -s $K/guest.pw ] && echo non-empty || echo EMPTY-OR-ABSENT)"
echo "manifest sha $(sha256sum < $A/MANIFEST.sha256 | cut -c1-16) in-r11 $(sha256sum < $A/in-r11/MANIFEST.sha256 | cut -c1-16)"
echo "END $(date -u +%FT%TZ) rc=0"
