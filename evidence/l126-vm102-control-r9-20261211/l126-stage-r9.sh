#!/bin/bash
# l126-stage-r9.sh - L126 R9 staging, host side (ruling 20261211T215548Z cf6bcb0e ALLOW_RUNTIME, condition 1).
# Pattern: L117's r5n-stage.sh (b7306c4d).
#   prep   desk only: assemble $D from the exact sources and check every pin and the MON_SHA binding; no stand contact
#            - l126-seq.sh, l126-mon.py: this directory (R9, = qdev-host lane commit 6aeec89c evidence copies)
#            - l125-stand.sh, l125-procinv.py: apple-virgl 36e3bb49fa evidence/runs/l125-hdmi-display1-stand/
#            - l126-s0-r9.sh, l126-params-r9.sh: stage-r9/ (the S0 call and the read-only params draft)
#   check  desk only: re-check $D (six files, pins, binding)
#   send GOFILE   a stand write: run only by the coordinator, or by L126 under the coordinator's GO file.  check, then
#            host -> laptop $IN (refused if $IN exists), then the pins re-checked on the laptop.  Nothing else.
# The params (the coordinator's pre-window record) are not staged here: the coordinator places $IN/params after its
# review of `l126-params-r9.sh BUILD` on the laptop (l126-s0-r9.sh checks them again).
set -uo pipefail
W=/srv/project/_l126_vm104hang/vm102-control; D=$W/stage-r9; H=root@10.90.10.55; IN=/root/uvg/l126-in/r9
AV=/srv/project/apple-virgl; AVREV=36e3bb49fad435e1a4b7a45390734a570874a003; AVDIR=evidence/runs/l125-hdmi-display1-stand
S0SHA=63f1b1007fa4feb8db47f74742fcc6277e77706e0d184157be69ad9b5c685fff   # stage-r9/l126-s0-r9.sh
PRSHA=487448246dbccc0b2bfe60045a883a98c54e9c3d5c92cbf33af8496b83623dfc   # stage-r9/l126-params-r9.sh
PINS="249cc6a08b50f1c348ce07ef5e46bc39177495311310b3a6db4b67139be755d6  l126-seq.sh
57a8282d62fd67161c824362b85e6c9c69f490fa2166d9259bac39d674b46eea  l126-mon.py
086b140a34073acaebb25c22b75c27728e51e7788af416cc1fc5877d0944aa04  l125-stand.sh
f0bd97456307dcf080e4217f987cce9915173385b9a93df95fa139817f2e6db1  l125-procinv.py
$S0SHA  l126-s0-r9.sh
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
  bash -n "$D/l126-seq.sh" && bash -n "$D/l126-s0-r9.sh" && bash -n "$D/l126-params-r9.sh" && bash -n "$D/l125-stand.sh" || { echo "SYNTAX FAIL"; return 9; }
  echo "CHECK OK: 6/6 pinned; MON_SHA = l126-mon.py; CTL_SHA, INV_SHA, WATCH_SHA as ruled"; }
case "${1:-}" in
prep)
  for f in l126-seq.sh l126-mon.py; do cp -p "$W/$f" "$D/$f" || exit 9; done
  git -C "$AV" archive "$AVREV" "$AVDIR/l125-stand.sh" "$AVDIR/l125-procinv.py" | tar -x -C "$D" --strip-components=3 || exit 9
  check;;
check) check;;
send)
  G=${2:-}; [ -f "$G" ] && grep -q -E '^GO .*L126' "$G" || { echo "usage: l126-stage-r9.sh send GOFILE (a coordinator GO file whose first line starts 'GO' and names L126)"; exit 2; }
  echo "STAGE-L126-R9 $(date -u +%FT%TZ) GO $G ($(sha256sum < "$G" | cut -c1-16))"
  check || { echo "nothing sent"; exit 9; }
  timeout 60 ssh -o BatchMode=yes -o ConnectTimeout=10 "$H" "[ ! -e $IN ] && install -d -m 0700 -o root -g root $IN" < /dev/null \
    || { echo "REFUSE: $IN exists already (or mkdir failed): nothing sent"; exit 9; }
  timeout 120 scp -q -p -o BatchMode=yes -o ConnectTimeout=10 "$D"/* "$H:$IN/" < /dev/null || { echo "SCP FAIL (partial $IN: check before reuse)"; exit 9; }
  printf '%s\n' "$PINS" | timeout 60 ssh -o BatchMode=yes -o ConnectTimeout=10 "$H" \
    "cd $IN && sha256sum -c --strict - && [ \$(ls -A | wc -l) = 6 ] && chmod 0755 l126-s0-r9.sh l126-params-r9.sh && echo \"STAGED 6/6 $IN \$(stat -c '%a %U' $IN)\""
  r=$?; echo "stage rc=$r $(date -u +%FT%TZ)"; exit $r;;
*) echo "usage: l126-stage-r9.sh prep | check | send GOFILE"; exit 2;;
esac
