#!/bin/bash
# archive-r11b.sh - L126 R11b (GO-R11B 31484c1b: A1 rc 0 08:46:43Z, B1 pre-submit STOP 08:47:40Z (cfg refs by inode),
# exit 1 rc 4 (procinv mid-exit race), exit 2 rc 0 08:50:00Z, released; guest.pw disposed 08:50:07Z): move this
# window's records out of K and out of IN r11b, by exact names, with manifests.  Run ONLY under the coordinator's
# archive GO (coordinator 2026-12-12: "Keep the archive of the r11b outputs as a separate GO step").  Laptop, root, one
# call (ssh root@10.90.10.55 bash -s < this file).  The steps of archive-attempt2.sh (run 08:03:20Z rc 0); only the names
# and one precondition differ: the K listing read 2026-12-12T09:2xZ, read-only (85 entries), and IN r11b's eight
# phase-output names.  Precondition change: the stand may be held by ANOTHER lane (L117 holds it from 09:14:49Z with
# VM 102 running), so "released and VM 102 stopped" becomes "L126's exit is done and the lock is not L126's"; this
# script touches only L126's K and IN r11b, never the lock, VM 102 or another lane's files.
# Removes nothing; mv -n into a fresh directory only; guest.pw (absent now) stays outside the listing; IN r11b's six
# staged files and params stay in place at their pins; refuses before any move unless the listings are exactly the
# names below and no L126 process is alive; K and IN r11b must be clear afterwards.
set -u
K=/root/uvg/l126; IN=/root/uvg/l126-in/r11b
KE=(102.stage 104.line 104.pin 62-s0.conf 63-A.conf 63-A.diff 63-B.conf 63-B.diff 63-files.sha L126.STOP arms
    ask.tmp callers.txt card2-baseline.txt client-copies.txt client-shas.txt current-run cutover-unit.txt
    exit-inventory.txt exit-mf-20261212T084950Z-1997309.txt exit-unit-20261212T084950Z-1997309.txt
    guest-drv.pin guest-irqs.pin guest-tools.pin guest.hostkey.pin guest.id guest.known_hosts holders-s0.txt
    inventory-082316.366033841.txt inventory-082317.013528845.txt inventory-082322.309273080.txt
    inventory-082323.224468701.txt inventory-082408.631435756.txt inventory-082412.008254918.txt
    inventory-082428.359232998.txt inventory-082432.184852911.txt inventory-082432.364159752.txt
    inventory-082844.317948459.txt inventory-084641.962916818.txt inventory-084734.036622312.txt
    inventory-084734.246955823.txt inventory-084735.520412221.txt inventory-084740.092514762.txt
    inventory-084740.415706404.txt inventory-084844.979005386.txt inventory-084846.362838910.txt
    inventory-084848.043671677.txt inventory-084848.371255533.txt inventory-084951.236797493.txt
    inventory-084952.608959325.txt inventory-084952.791573384.txt inventory-084953.862642141.txt
    inventory-084955.283637921.txt inventory-084956.446643092.txt inventory-084958.164509128.txt
    l125.log op.lock panelctl.pin phase precheck-20261212T082324Z-1935852 precheck-20261212T082352Z-1936724
    prior-pending.json restart102.sha run-A1-pre-sleep1-half.png run-A1-pre-sleep2-half.png run-A1-wake1-half.png
    run-A1-wake2-half.png runs s0-102-sha.txt s0-bound.sha s0-serial.txt s0-tuple.json s0-tuple.txt s0.txt seat.pin
    seq.log shot-A1-pre-sleep1.out shot-A1-pre-sleep2.out shot-A1-sleep1.out shot-A1-sleep2.out shot-A1-wake1.out
    shot-A1-wake2.out state.log units-now.txt units-s0.txt)
IE=(arm-A1-r11b.out arm-B1-r11b.out cutover-r11b.out exit-r11b-2.out exit-r11b.out s0-r11b.local.out s0-r11b.out
    s1-r11b.out)
PINS="d300b549535e4a0d6ab417c269edd1a8d4b91fbfe8e05433224f5b7bbf8c476a  l126-seq.sh
e039ac2884f161413b12807d9e7bb8306525b71a83fe7f7974aa82bac4800c2a  l126-mon.py
e13fa4c160f2b680331163d42c096ff915899cfdc5e23dc9c04c442a5a4bfbe9  l125-stand.sh
f0bd97456307dcf080e4217f987cce9915173385b9a93df95fa139817f2e6db1  l125-procinv.py
587777326447043549ebfc0242819d5914cfaaa5ba35cf85eded5391591d2357  l126-s0-r11b.sh
487448246dbccc0b2bfe60045a883a98c54e9c3d5c92cbf33af8496b83623dfc  l126-params-r9.sh"
PARAMS="6001eca7ce4c816a7642b0f69c20d0cefe3758fc37c20149801a7ce5c5de7b2e  params"
refuse(){ echo "REFUSE: $*; nothing moved"; exit 9; }
echo "ARCHIVE-R11B $(date -u +%FT%TZ) on $(hostname)"
P=$(ps -eo pid,args | grep -e '[/]root/uvg/l126/bin/'); [ -z "$P" ] || refuse "an L126 process is alive: $P"
O=$(cat /root/gl-arm64-lane/lock.owner 2>/dev/null)
[ -e $K/phase/exit.done ] && ! printf '%s' "$O" | grep -q -E '^L126( |$)' || refuse "L126's exit is not done or the lock is L126's [$O]"
X=$(cd $K && find . -mindepth 1 -maxdepth 1 ! -name bin ! -name params ! -name 'archive-*' ! -name guest.pw -printf '%P\n' | LC_ALL=C sort)
[ "$X" = "$(printf '%s\n' "${KE[@]}" | LC_ALL=C sort)" ] || refuse "K's listing is not the recorded set: [$(printf '%s' "$X" | paste -sd' ')]"
Y=$(cd $IN && find . -mindepth 1 -maxdepth 1 -printf '%P\n' | LC_ALL=C sort)
[ "$Y" = "$( { printf '%s\n' "${IE[@]}" params; printf '%s\n' "$PINS" | awk '{print $2}'; } | LC_ALL=C sort)" ] || refuse "IN's listing is not the recorded set: [$(printf '%s' "$Y" | paste -sd' ')]"
(cd $IN && printf '%s\n' "$PINS" "$PARAMS" | sha256sum -c --strict --quiet -) || refuse "a staged file or params in $IN is not at its pin"
A=$K/archive-r11b-$(date -u +%Y%m%dT%H%M%SZ)
[ ! -e "$A" ] && mkdir -m 0700 "$A" && mkdir -m 0700 "$A/in-r11b" || refuse "cannot create $A"
(cd $K && find "${KE[@]}" -type f -print0 | xargs -0 -r sha256sum) > "$A/MANIFEST.sha256" || { echo "MANIFEST FAIL (nothing moved; $A left empty)"; exit 9; }
(cd $K && find "${KE[@]}" -type l -printf '%p -> %l\n') > "$A/SYMLINKS.txt"
(cd $IN && sha256sum "${IE[@]}") > "$A/in-r11b/MANIFEST.sha256" || { echo "IN MANIFEST FAIL (nothing moved)"; exit 9; }
(cd $K && mv -n -- "${KE[@]}" "$A/") || { echo "MOVE FAIL K (partial: see $A)"; exit 9; }
(cd $IN && mv -n -- "${IE[@]}" "$A/in-r11b/") || { echo "MOVE FAIL IN (partial: see $A/in-r11b)"; exit 9; }
(cd "$A" && sha256sum -c --quiet MANIFEST.sha256) && (cd "$A/in-r11b" && sha256sum -c --quiet MANIFEST.sha256) || { echo "VERIFY FAIL"; exit 9; }
echo "archived: K ${#KE[@]} entries ($(grep -c '' $A/MANIFEST.sha256) files, $(grep -c '' $A/SYMLINKS.txt) symlinks) and IN ${#IE[@]} files into $A; manifests verified"
R=$(cd $K && find . -mindepth 1 -maxdepth 1 ! -name bin ! -name params ! -name 'archive-*' ! -name guest.pw -printf '%P ')
[ -z "$R" ] || { echo "K NOT CLEAR after the move: [$R]"; exit 9; }
echo "K now: $(cd $K && find . -mindepth 1 -maxdepth 1 -printf '%P ')"
Z=$(cd $IN && find . -mindepth 1 -maxdepth 1 -printf '%P\n' | LC_ALL=C sort)
[ "$Z" = "$( { echo params; printf '%s\n' "$PINS" | awk '{print $2}'; } | LC_ALL=C sort)" ] || { echo "IN NOT CLEAR after the move: [$(printf '%s' "$Z" | paste -sd' ')]"; exit 9; }
echo "IN now: $(cd $IN && find . -mindepth 1 -maxdepth 1 -printf '%P ')"
(cd $IN && printf '%s\n' "$PINS" "$PARAMS" | sha256sum -c --strict --quiet -) && echo "IN: 6/6 pinned, params 6001eca7" || { echo "IN PIN FAIL after the move"; exit 9; }
echo "guest.pw (stat only): $(stat -c '%F %a %U:%G' $K/guest.pw 2>&1)"
echo "manifest sha $(sha256sum < $A/MANIFEST.sha256 | cut -c1-16) in-r11b $(sha256sum < $A/in-r11b/MANIFEST.sha256 | cut -c1-16)"
echo "END $(date -u +%FT%TZ) rc=0"
