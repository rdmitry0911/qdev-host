#!/bin/bash
# l126-stage-r11b.sh - L126 R11 addendum 4 staging, host side: l126-stage-r11.sh (b7e55726, as used in the R11 windows)
# with only the addendum-4 pins and the r11b names.  Changed: the sequence (d300b549 = R11 38658996 + the MON_SHA line),
# the monitor (e039ac28 = R11 81cf303d + G-SANDBOX-MCSD-APFS-PROPS) and the S0 call (l126-s0-r11b.sh 58777732 = R11
# d1e62d2e + those two pins and the r11b names); their source is the committed r11b/ directory of the lane branch
# (qdev-host lane/l126-vm102-control-r11-20261212, evidence/l126-vm102-control-r11-20261212/r11b/).  Byte-identical:
# the controller l125-stand.sh e13fa4c1 and l125-procinv.py f0bd9745 (AppleVirgl main 0278973b9e) and the params draft
# l126-params-r9.sh 48744824 (stage-r9/).  Stage dir stage-r11b/, laptop IN /root/uvg/l126-in/r11b (the R11 IN
# /root/uvg/l126-in/r11 is left as it is).  guest.pw is NOT staged here: osxpve places it at /root/uvg/l126/guest.pw
# (root 0600) on the coordinator's request; l126-s0-r11b.sh checks it by stat only.
#   prep   desk only: assemble $D from the exact sources and check every pin and the MON_SHA binding; no stand contact
#   check  desk only: re-check $D (six files, pins, binding)
#   send GOFILE   a stand write: run only by the coordinator, or by L126 under the coordinator's GO file.  check, then
#            host -> laptop $IN (refused if $IN exists), then the pins re-checked on the laptop.  Nothing else.
set -uo pipefail
W=/srv/project/_l126_vm104hang/vm102-control; D=$W/stage-r11b; H=root@10.90.10.55; IN=/root/uvg/l126-in/r11b
SRC=/srv/project/_l126_vm104hang/qdh-r11/evidence/l126-vm102-control-r11-20261212/r11b
AV=/srv/project/apple-virgl; AVREV=0278973b9e042b9fb0c32ad624c8ace2a568c849; AVDIR=evidence/runs/l125-hdmi-display1-stand
S0SHA=587777326447043549ebfc0242819d5914cfaaa5ba35cf85eded5391591d2357   # r11b/l126-s0-r11b.sh
PRSHA=487448246dbccc0b2bfe60045a883a98c54e9c3d5c92cbf33af8496b83623dfc   # stage-r9/l126-params-r9.sh (unchanged)
PINS="d300b549535e4a0d6ab417c269edd1a8d4b91fbfe8e05433224f5b7bbf8c476a  l126-seq.sh
e039ac2884f161413b12807d9e7bb8306525b71a83fe7f7974aa82bac4800c2a  l126-mon.py
e13fa4c160f2b680331163d42c096ff915899cfdc5e23dc9c04c442a5a4bfbe9  l125-stand.sh
f0bd97456307dcf080e4217f987cce9915173385b9a93df95fa139817f2e6db1  l125-procinv.py
$S0SHA  l126-s0-r11b.sh
$PRSHA  l126-params-r9.sh"
check(){
  ( cd "$D" && printf '%s\n' "$PINS" | sha256sum -c --strict - ) && [ "$(ls -A "$D" | wc -l)" = 6 ] \
    || { echo "STAGE DIR $D MISMATCH (pins or file count)"; return 9; }
  local m; m=$(grep -E '^MON_SHA=' "$D/l126-seq.sh"); [ "$(grep -c -E '^MON_SHA=' "$D/l126-seq.sh")" = 1 ] \
    && [ "${m:8:64}" = "$(sha256sum < "$D/l126-mon.py" | cut -c1-64)" ] || { echo "MON_SHA BINDING FAIL: [$m]"; return 9; }
  for v in "CTL_SHA l125-stand.sh" "INV_SHA l125-procinv.py"; do set -- $v
    [ "$(grep -E "^$1=" "$D/l126-seq.sh" | cut -c$(( ${#1} + 2 ))-$(( ${#1} + 65 )))" = "$(sha256sum < "$D/$2" | cut -c1-64)" ] \
      || { echo "$1 BINDING FAIL"; return 9; }; done
  grep -q -E '^WATCH_SHA=06d5d2b5aceeccf74ff3a29d8ad4d3eeb60e3ba2a0c26c73c3ce402c7e4d4931 ' "$D/l126-seq.sh" || { echo "WATCH_SHA FAIL"; return 9; }
  bash -n "$D/l126-seq.sh" && bash -n "$D/l126-s0-r11b.sh" && bash -n "$D/l126-params-r9.sh" && bash -n "$D/l125-stand.sh" || { echo "SYNTAX FAIL"; return 9; }
  echo "CHECK OK: 6/6 pinned; MON_SHA = l126-mon.py; CTL_SHA (0278973b9e), INV_SHA, WATCH_SHA as ruled"; }
case "${1:-}" in
prep)
  [ ! -e "$D" ] && mkdir -m 0750 "$D" || { echo "REFUSE prep: $D exists"; exit 9; }
  for f in l126-seq.sh l126-mon.py l126-s0-r11b.sh; do cp -p "$SRC/$f" "$D/$f" || exit 9; done
  cp -p "$W/stage-r9/l126-params-r9.sh" "$D/l126-params-r9.sh" || exit 9
  git -C "$AV" archive "$AVREV" "$AVDIR/l125-stand.sh" "$AVDIR/l125-procinv.py" | tar -x -C "$D" --strip-components=3 || exit 9
  check;;
check) check;;
send)
  G=${2:-}; [ -f "$G" ] && grep -q -E '^GO .*L126' "$G" || { echo "usage: l126-stage-r11b.sh send GOFILE (a coordinator GO file whose first line starts 'GO' and names L126)"; exit 2; }
  echo "STAGE-L126-R11B $(date -u +%FT%TZ) GO $G ($(sha256sum < "$G" | cut -c1-16))"
  check || { echo "nothing sent"; exit 9; }
  timeout 60 ssh -o BatchMode=yes -o ConnectTimeout=10 "$H" "[ ! -e $IN ] && install -d -m 0700 -o root -g root $IN" < /dev/null \
    || { echo "REFUSE: $IN exists already (or mkdir failed): nothing sent"; exit 9; }
  timeout 120 scp -q -p -o BatchMode=yes -o ConnectTimeout=10 "$D"/* "$H:$IN/" < /dev/null || { echo "SCP FAIL (partial $IN: check before reuse)"; exit 9; }
  printf '%s\n' "$PINS" | timeout 60 ssh -o BatchMode=yes -o ConnectTimeout=10 "$H" \
    "cd $IN && sha256sum -c --strict - && [ \$(ls -A | wc -l) = 6 ] && chmod 0755 l126-s0-r11b.sh l126-params-r9.sh && echo \"STAGED 6/6 $IN \$(stat -c '%a %U' $IN)\""
  r=$?; echo "stage rc=$r $(date -u +%FT%TZ)"; exit $r;;
*) echo "usage: l126-stage-r11b.sh prep | check | send GOFILE"; exit 2;;
esac
