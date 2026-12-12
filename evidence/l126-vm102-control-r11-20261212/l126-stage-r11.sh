#!/bin/bash
# l126-stage-r11.sh - L126 R11 staging, host side: l126-stage-r10.sh (1ddc29da, as used in the R10 window) with the R11
# pins (sequence and monitor from r11w/ once filed; the controller l125-stand.sh e13fa4c1 from AppleVirgl main
# 0278973b9e, S102 R3 with `halted`; l125-procinv.py there is f0bd9745, unchanged), the R11 S0 call
# (stage-r11/l126-s0-r11.sh) and the r11 names (stage dir stage-r11/, laptop IN /root/uvg/l126-in/r11).  The
# params-draft pin is R9's, unchanged.  guest.pw is NOT staged here: osxpve places it at /root/uvg/l126/guest.pw
# (root 0600) on the coordinator's request; l126-s0-r11.sh checks it by stat only.
#   prep   desk only: assemble $D from the exact sources and check every pin and the MON_SHA binding; no stand contact
#            - l126-seq.sh, l126-mon.py: r11w/ (the R11 sequence and monitor)
#            - l125-stand.sh, l125-procinv.py: AppleVirgl 0278973b9e evidence/runs/l125-hdmi-display1-stand/
#            - l126-params-r9.sh: stage-r9/ (the read-only params draft, unchanged); l126-s0-r11.sh: stage-r11/
#   check  desk only: re-check $D (six files, pins, binding)
#   send GOFILE   a stand write: run only by the coordinator, or by L126 under the coordinator's GO file.  check, then
#            host -> laptop $IN (refused if $IN exists), then the pins re-checked on the laptop.  Nothing else.
set -uo pipefail
W=/srv/project/_l126_vm104hang/vm102-control; D=$W/stage-r11; H=root@10.90.10.55; IN=/root/uvg/l126-in/r11
AV=/srv/project/apple-virgl; AVREV=0278973b9e042b9fb0c32ad624c8ace2a568c849; AVDIR=evidence/runs/l125-hdmi-display1-stand
S0SHA=e027cb7be2a3ea8f5e70f2d478b3dd0eea1fe1ec65ccb451cd57c1921cb463b5   # stage-r11/l126-s0-r11.sh
PRSHA=487448246dbccc0b2bfe60045a883a98c54e9c3d5c92cbf33af8496b83623dfc   # stage-r9/l126-params-r9.sh (unchanged)
PINS="8a21a38b7e35d1a7248e19197f99c19560f19cd613b3d14674c5b8965fc8598e  l126-seq.sh
b9a2a25e8eba4f0c052884359f8d8d23e8508499e853f8abc59e776adf7031a1  l126-mon.py
e13fa4c160f2b680331163d42c096ff915899cfdc5e23dc9c04c442a5a4bfbe9  l125-stand.sh
f0bd97456307dcf080e4217f987cce9915173385b9a93df95fa139817f2e6db1  l125-procinv.py
$S0SHA  l126-s0-r11.sh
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
  bash -n "$D/l126-seq.sh" && bash -n "$D/l126-s0-r11.sh" && bash -n "$D/l126-params-r9.sh" && bash -n "$D/l125-stand.sh" || { echo "SYNTAX FAIL"; return 9; }
  echo "CHECK OK: 6/6 pinned; MON_SHA = l126-mon.py; CTL_SHA (0278973b9e), INV_SHA, WATCH_SHA as ruled"; }
case "${1:-}" in
prep)
  for f in l126-seq.sh l126-mon.py; do cp -p "$W/r11w/$f" "$D/$f" || exit 9; done
  cp -p "$W/stage-r9/l126-params-r9.sh" "$D/l126-params-r9.sh" || exit 9
  git -C "$AV" archive "$AVREV" "$AVDIR/l125-stand.sh" "$AVDIR/l125-procinv.py" | tar -x -C "$D" --strip-components=3 || exit 9
  check;;
check) check;;
send)
  G=${2:-}; [ -f "$G" ] && grep -q -E '^GO .*L126' "$G" || { echo "usage: l126-stage-r11.sh send GOFILE (a coordinator GO file whose first line starts 'GO' and names L126)"; exit 2; }
  echo "STAGE-L126-R11 $(date -u +%FT%TZ) GO $G ($(sha256sum < "$G" | cut -c1-16))"
  check || { echo "nothing sent"; exit 9; }
  timeout 60 ssh -o BatchMode=yes -o ConnectTimeout=10 "$H" "[ ! -e $IN ] && install -d -m 0700 -o root -g root $IN" < /dev/null \
    || { echo "REFUSE: $IN exists already (or mkdir failed): nothing sent"; exit 9; }
  timeout 120 scp -q -p -o BatchMode=yes -o ConnectTimeout=10 "$D"/* "$H:$IN/" < /dev/null || { echo "SCP FAIL (partial $IN: check before reuse)"; exit 9; }
  printf '%s\n' "$PINS" | timeout 60 ssh -o BatchMode=yes -o ConnectTimeout=10 "$H" \
    "cd $IN && sha256sum -c --strict - && [ \$(ls -A | wc -l) = 6 ] && chmod 0755 l126-s0-r11.sh l126-params-r9.sh && echo \"STAGED 6/6 $IN \$(stat -c '%a %U' $IN)\""
  r=$?; echo "stage rc=$r $(date -u +%FT%TZ)"; exit $r;;
*) echo "usage: l126-stage-r11.sh prep | check | send GOFILE"; exit 2;;
esac
