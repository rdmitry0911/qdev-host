#!/bin/bash
# l126-s0-r11c.sh - L126 R11 addendum 5 S0 call: l126-s0-r11b.sh (58777732, as run in the R11b window) with only the new
# sequence and monitor pins (the R11c seq and mon of r11c/) and the r11c names (IN /root/uvg/l126-in/r11c, s0-r11c.out,
# archive-pre-r11c-); every check below is R11b's.  The controller and procinv pins are unchanged (procinv f0bd9745).
# (R11b text:) l126-s0-r11b.sh - L126 R11 addendum 4 S0 call: l126-s0-r11.sh (d1e62d2e, as run in the R11 windows) with only the new
# sequence and monitor pins (seq d300b549 = R11 + the MON_SHA line; mon e039ac28 = R11 + G-SANDBOX-MCSD-APFS-PROPS) and
# the r11b names (IN /root/uvg/l126-in/r11b, s0-r11b.out); every check below is R11's.
# (R11 text:) l126-s0-r11.sh - L126 R11 S0 call: l126-s0-r10.sh (0f204fb9, as run in the R10 window) with the R11 pins (sequence,
# monitor, controller l125-stand.sh e13fa4c1 of AppleVirgl main 0278973b9e), the r11 names (IN /root/uvg/l126-in/r11,
# s0-r11.out, archive-pre-r11-<UTC>) and one gate change: $K/guest.pw (the in-guest halt's sudo stdin, placed by
# osxpve on the coordinator's request) must be present as a non-empty regular file, not a symlink, root:root 0600; it
# is admitted in the K listing, checked by stat only (never read, printed, copied or moved; the pre-window archive
# moves only bin/ and params).  Every other check below is R10's (= R9's).
# (R10 text:) l126-s0-r10.sh - L126 R10 S0 call: l126-s0-r9.sh (as run in the R9 window) with only the R10 sequence pin and the
# r10 names (IN /root/uvg/l126-in/r10, s0-r10.out, archive-pre-r10-<UTC>); every check below is R9's.
# (R9 text:) l126-s0-r9.sh - L126 R9 S0 call (ruling 20261211T215548Z cf6bcb0e ALLOW_RUNTIME, condition 1).  Laptop, root, ONE
# call, only under the coordinator's fresh GO for S0 (after L117 R5o's W7 and the coordinator's check of R5o's A1
# settings record, condition 2).  A staging helper, not part of the reviewed sequence: it installs the exact staged
# tuple and then runs the reviewed `l126-seq.sh s0` unchanged.  Pattern: L117's reviewed S0 (l117-s0-r5m.sh).
#   read-only: no overrides in the environment; the staged inputs in $IN at their pins; the sequence's MON_SHA/CTL_SHA/
#     INV_SHA/WATCH_SHA lines equal the pins (MON_SHA = the staged monitor); the stand's watcher at its pin; the
#     coordinator's params ($IN/params): exactly the ten S0 keys once each, the reviewed 8 GB tuple values, and the
#     five file values equal to the live files; the gate (lock released, no owner, flock free, VM 102 stopped,
#     102-gpu0r MainPID 0, no L126 latch, no earlier L126 phase record); $K holds nothing but bin/, params, archive-*
#   -> earlier bin/ and params (if any) moved into $K/archive-pre-r9-<UTC> (manifest, mv -n, verified)
#   -> install the four bound objects into $K/bin (0755 root, sha re-checked) and params into $K/params (0600)
#   -> `timeout 3000 $K/bin/l126-seq.sh s0` (each step has its own cap; 3000 s is only the ceiling), output also in
#      $IN/s0-r9.out.  S0 takes no claim: s1 takes it after the coordinator has read the S0 record.
# Never reads, prints or copies the guest password (guest.pw: stat only).  Removes nothing.  Exit 9: refused before any
# change; 2: usage.
set -u
[ $# = 0 ] || { echo "usage: l126-s0-r11c.sh   (no arguments)" >&2; exit 2; }
K=/root/uvg/l126; IN=/root/uvg/l126-in/r11c; L=/root/gl-arm64-lane; FL=/root/uvg/.stand-102.lock
SEQ=c9e8f33b662eb7da4f2d3eeb6ec5b70cc8dd093ed3aa4b43039a406f546b0aa3   # l126-seq.sh R11c (addendum 5 (a) pin, (b), (c1))
MON=bdccef93c0bf7727947749517038f00a2e462dd0c692e6ca2a0897bff633b2a9   # l126-mon.py R11c (addendum 5 (a); = the seq's MON_SHA)
CTL=e13fa4c160f2b680331163d42c096ff915899cfdc5e23dc9c04c442a5a4bfbe9   # l125-stand.sh, AppleVirgl main 0278973b9e (S102 R3, + halted)
INV=f0bd97456307dcf080e4217f987cce9915173385b9a93df95fa139817f2e6db1   # l125-procinv.py, apple-virgl 36e3bb49fa
WATCH=06d5d2b5aceeccf74ff3a29d8ad4d3eeb60e3ba2a0c26c73c3ce402c7e4d4931; WATCHP=/root/uvg/intx-watch/intx-watch.py
CONF=f9d2b457af9655298b7e4c985092de6bfd0248614a45b63ce1a5bee4f3b334f3   # 102.conf, the 8 GB tuple (R7 condition 1)
RCMEM=fd9228eacb76187dadbcd8c7e4b84c0d7f38f891b75d8cc23528d30035349a15  # mem/102.cfg, the 8 GB tuple
KEYS="DROPIN62_S0 ENV102_S0 CONF102_S0 RCMEM_S0 CLIENT_S0 S0_OC S0_OD GUEST_FP GUEST_HOSTKEY GUEST_BUILD"
D62=/etc/systemd/system/qdev-host-device@102-gpu0r.service.d/62-l125-vm102-smoke22.conf
s(){ local h; h=$(sha256sum < "$1" 2>/dev/null) && echo "${h:0:64}" || echo absent; }
ts(){ date -u +%FT%TZ; }
refuse(){ echo "REFUSE: $*; nothing changed"; exit 9; }
echo "L126 S0 R11c $(ts) on $(hostname)"
[ "$(id -u)" = 0 ] || refuse "not root"
OV=$(env | grep -E '^(L126_|L125_|L117_|SEQ_DRY=|RESTART_S=|S0_OC=|S0_OD=)' | cut -d= -f1 | paste -sd' ')
[ -z "$OV" ] || refuse "overrides set in this environment: $OV"
echo "== staged inputs ($IN)"
for p in "l126-seq.sh $SEQ" "l126-mon.py $MON" "l125-stand.sh $CTL" "l125-procinv.py $INV"; do set -- $p
  h=$(s "$IN/$1"); echo "  $1 $h"; [ "$h" = "$2" ] || refuse "staged $1 is $h, not $2"; done
[ ! -e "$IN/s0-r11c.out" ] || refuse "$IN/s0-r11c.out exists (S0 R11c already ran: a second S0 needs a new GO)"
b(){ local v; v=$(grep -E "^$1=" "$IN/l126-seq.sh"); [ "$(grep -c -E "^$1=" "$IN/l126-seq.sh")" = 1 ] && [ "${v:${#1}+1:64}" = "$2" ] \
  && [[ ${v:${#1}+65:1} =~ ^[[:space:]]?$ ]]; }
b MON_SHA "$MON" && b CTL_SHA "$CTL" && b INV_SHA "$INV" && b WATCH_SHA "$WATCH" \
  || refuse "the staged sequence's MON_SHA/CTL_SHA/INV_SHA/WATCH_SHA lines are not exactly the pins"
echo "  binding: MON_SHA = the staged monitor ${MON:0:16}; CTL_SHA ${CTL:0:16}, INV_SHA ${INV:0:16}, WATCH_SHA ${WATCH:0:16}"
h=$(s "$WATCHP"); echo "  watcher $WATCHP $h"; [ "$h" = "$WATCH" ] || refuse "the stand's watcher is $h, not $WATCH"
echo "== params ($IN/params, the coordinator's pre-window record)"
P=$IN/params; [ -f "$P" ] && [ ! -L "$P" ] || refuse "no regular file $P"
PE=$(awk -v keys="$KEYS" 'BEGIN { n = split(keys, K, " "); for (i = 1; i <= n; i++) want[K[i]] = 1 }
  { if ($0 !~ /^[A-Z0-9_]+=[^[:space:]]+$/) { print "line " NR " is not KEY=VALUE (one token)"; next }
    k = substr($0, 1, index($0, "=") - 1); if (!(k in want)) { print "line " NR ": unknown key " k; next }
    if (++seen[k] > 1) print "line " NR ": " k " repeated" }
  END { for (k in want) if (!(k in seen)) print k " missing" }' "$P")
[ -z "$PE" ] || refuse "params: $(printf '%s' "$PE" | paste -sd';')"
pv(){ awk -F= -v k="$1" '$1==k{print substr($0,length(k)+2)}' "$P"; }
for k in DROPIN62_S0 ENV102_S0 CLIENT_S0; do [[ $(pv $k) =~ ^[0-9a-f]{64}$ ]] || refuse "params: $k is not a sha256"; done
[ "$(pv CONF102_S0)" = "$CONF" ] && [ "$(pv RCMEM_S0)" = "$RCMEM" ] || refuse "params: CONF102_S0/RCMEM_S0 are not the reviewed 8 GB tuple ($CONF, $RCMEM)"
[[ $(pv GUEST_HOSTKEY) =~ ^[A-Za-z0-9+/]+=*$ ]] && [[ $(pv GUEST_FP) =~ ^SHA256:[A-Za-z0-9+/]{43}$ ]] || refuse "params: GUEST_HOSTKEY/GUEST_FP malformed"
for f in "DROPIN62_S0 $D62" "ENV102_S0 /etc/qdev-host/units/102-gpu0r.env" "CONF102_S0 /etc/pve/qemu-server/102.conf" \
         "RCMEM_S0 /var/lib/qdev-host/mem/102.cfg" "CLIENT_S0 /usr/local/bin/qdev-panelctl"; do set -- $f
  h=$(s "$2"); echo "  $1 $(pv $1) live $2 $h"; [ "$h" = "$(pv $1)" ] || refuse "params: $1 is not the live $2"; done
echo "  S0_OC [$(pv S0_OC)] S0_OD [$(pv S0_OD)] GUEST_FP $(pv GUEST_FP) GUEST_BUILD $(pv GUEST_BUILD) params sha $(s "$P")"
echo "== gate (read-only)"
[ -f "$FL" ] || refuse "no $FL"
LS=$(cat $L/lock.state 2>&1); FN=held; flock -n -o "$FL" true && FN=0; Q=$(qm status 102 2>&1)   # = the seq's S0 flock test
UP=$(systemctl show -p MainPID --value qdev-host-device@102-gpu0r 2>&1)
echo "  lock=$LS owner=$(test -e $L/lock.owner && echo PRESENT || echo absent) flock=$FN [$Q] 102-gpu0r MainPID=$UP"
[ "$LS" = released ] && [ ! -e $L/lock.owner ] && [ "$FN" = 0 ] && [ "$Q" = "status: stopped" ] && [ "$UP" = 0 ] \
  || refuse "the stand is not stopped and released"
if [ -e "$K" ]; then
  [ -d "$K" ] && [ ! -L "$K" ] || refuse "$K is not a directory"
  X=$(cd "$K" && find . -mindepth 1 -maxdepth 1 ! -name bin ! -name params ! -name 'archive-*' ! -name guest.pw -printf '%P ')
  [ -z "$X" ] || refuse "$K holds earlier L126 records [$X] (latches, phase or window files): the coordinator decides"
fi
# R11: the coordinator-placed guest.pw (stat only; its content is never read here)
GP=$K/guest.pw; GPS=$(stat -c '%F %a %U %G' "$GP" 2>&1)
[ ! -L "$GP" ] && [ -f "$GP" ] && [ -s "$GP" ] && [ "$GPS" = "regular file 600 root root" ] \
  || refuse "no coordinator-placed $GP as a non-empty regular file root:root 0600 (stat: [$GPS]; the in-guest halt needs it)"
echo "  guest.pw: $GPS, non-empty (stat only)"
echo "  $K: $( [ -e $K ] && (cd $K && find . -mindepth 1 -maxdepth 2 -printf '%P ') || echo absent)"
echo "== install $(ts)"
install -d -m 0700 -o root -g root "$K" "$K/bin" || { echo "MKDIR FAIL"; exit 9; }
E=(); [ -z "$(ls -A $K/bin)" ] || E+=(bin); [ -e "$K/params" ] && E+=(params)
if [ "${#E[@]}" -gt 0 ]; then A=$K/archive-pre-r11c-$(date -u +%Y%m%dT%H%M%SZ)
  [ ! -e "$A" ] && mkdir -m 0700 "$A" && mkdir -m 0700 "$A/bin" || { echo "ARCHIVE DIR FAIL (nothing moved)"; exit 9; }
  (cd $K && find "${E[@]}" -type f -print0 | xargs -0 -r sha256sum) > "$A/MANIFEST.sha256" || { echo "MANIFEST FAIL (nothing moved)"; exit 9; }
  [ -e "$K/params" ] && { mv -n -- "$K/params" "$A/" || { echo "ARCHIVE FAIL params"; exit 9; }; }
  find "$K/bin" -mindepth 1 -maxdepth 1 -exec mv -n -- {} "$A/bin/" \; || { echo "ARCHIVE FAIL bin"; exit 9; }
  [ -z "$(ls -A $K/bin)" ] && (cd "$A" && sha256sum -c --quiet MANIFEST.sha256) || { echo "ARCHIVE VERIFY FAIL"; exit 9; }
  echo "  archived ${E[*]} ($(grep -c '' "$A/MANIFEST.sha256") files, verified) into $A"; fi
for p in "l126-seq.sh $SEQ" "l126-mon.py $MON" "l125-stand.sh $CTL" "l125-procinv.py $INV"; do set -- $p
  install -m 0755 -o root -g root "$IN/$1" "$K/bin/$1" && [ "$(s $K/bin/$1)" = "$2" ] && [ "$(stat -c '%a %U' $K/bin/$1)" = "755 root" ] \
    || { echo "INSTALL FAIL $1 ($K/bin partly installed)"; exit 9; }
  echo "  bin/$1 ${2:0:16} 0755 root"; done
install -m 0600 -o root -g root "$P" "$K/params" && [ "$(s $K/params)" = "$(s $P)" ] || { echo "INSTALL FAIL params"; exit 9; }
echo "  params $(s $K/params | cut -c1-16) 0600 root"
echo "== seq s0 $(ts)"
timeout 3000 "$K/bin/l126-seq.sh" s0 2>&1 | tee "$IN/s0-r11c.out"; R=${PIPESTATUS[0]}
echo "seq s0 rc=$R $(ts); s0.done: [$(cat $K/phase/s0.done 2>&1)]; latches: [$(ls $K/L126.STOP $K/PANEL.STOP 2>/dev/null | paste -sd' ')]"
echo "  lock.state=$(cat $L/lock.state) lock.owner=$(test -e $L/lock.owner && echo PRESENT || echo absent) $(qm status 102)"
echo "END $(ts) rc=$R"; exit "$R"
