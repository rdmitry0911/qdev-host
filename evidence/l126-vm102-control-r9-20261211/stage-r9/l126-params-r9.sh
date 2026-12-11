#!/bin/bash
# l126-params-r9.sh - L126 R9: a READ-ONLY draft of the coordinator's pre-window record ($K/params) for S0.  Laptop,
# root, after L117 R5o's W7 (VM 102 stopped, the stand released).  Writes nothing: the KEY=VALUE lines go to stdout,
# every note and every drift to stderr.  The coordinator reviews them and places the ten lines as
# /root/uvg/l126-in/r9/params; l126-s0-r9.sh then checks them again against the live files.
#   DROPIN62_S0 ENV102_S0 CONF102_S0 RCMEM_S0 CLIENT_S0   sha256 of the live files (the 8 GB tuple's CONF/RCMEM pins)
#   S0_OC S0_OD   VM 104's live qdev-host --on-connect/--on-disconnect values, "-" for none (read from /proc only;
#                 the sequence passes them unquoted, so a value with a space is reported and not printed)
#   GUEST_HOSTKEY GUEST_FP   VM 102's ed25519 key for 10.99.0.131 in /root/.ssh/known_hosts (the pre-window record of
#                 the guest key, the same source as L117's S0 pin), exactly one entry
#   GUEST_BUILD   the argument: VM 102's macOS build from the coordinator's recorded provenance (2026-12-11: 25G83, the
#                 guest's own loginwindow log in L117's ruled R5n lockdiag payload d623a178; R5o A1 recorded no build)
# Exit 0: all ten printed; 3: a value missing or a drift (see stderr); 2: usage.
set -u
[ $# = 1 ] && [[ $1 =~ ^[0-9]{2}[A-Z][0-9]{1,5}[a-z]?$ ]] || { echo "usage: l126-params-r9.sh GUEST_BUILD   (e.g. 25G83)" >&2; exit 2; }
BUILD=$1
CONF=f9d2b457af9655298b7e4c985092de6bfd0248614a45b63ce1a5bee4f3b334f3; RCMEM=fd9228eacb76187dadbcd8c7e4b84c0d7f38f891b75d8cc23528d30035349a15
D62=/etc/systemd/system/qdev-host-device@102-gpu0r.service.d/62-l125-vm102-smoke22.conf
s(){ local h; h=$(sha256sum < "$1" 2>/dev/null) && echo "${h:0:64}" || echo absent; }
note(){ echo "# $*" >&2; }; BAD=0; bad(){ echo "# DRIFT/MISSING: $*" >&2; BAD=1; }
note "l126-params-r9 $(date -u +%FT%TZ) on $(hostname): VM 102 [$(qm status 102 2>&1)], lock [$(cat /root/gl-arm64-lane/lock.state 2>&1)]"
for f in "DROPIN62_S0 $D62" "ENV102_S0 /etc/qdev-host/units/102-gpu0r.env" "CONF102_S0 /etc/pve/qemu-server/102.conf" \
         "RCMEM_S0 /var/lib/qdev-host/mem/102.cfg" "CLIENT_S0 /usr/local/bin/qdev-panelctl"; do set -- $f
  h=$(s "$2"); [ "$h" = absent ] && { bad "$2 unreadable"; continue; }; note "$1 = sha256 of $2"; echo "$1=$h"; done
[ "$(s /etc/pve/qemu-server/102.conf)" = "$CONF" ] || bad "102.conf is not the reviewed 8 GB tuple $CONF"
[ "$(s /var/lib/qdev-host/mem/102.cfg)" = "$RCMEM" ] || bad "mem/102.cfg is not the reviewed 8 GB tuple $RCMEM"
P=$(systemctl show -p MainPID --value qdev-host-device@104-gpu0r 2>/dev/null)
if [[ $P =~ ^[1-9][0-9]*$ ]] && [ -r /proc/$P/cmdline ]; then
  mapfile -d '' -t A < /proc/$P/cmdline; OC=-; OD=-; n=0
  for ((i = 0; i < ${#A[@]}; i++)); do case "${A[$i]}" in
    --on-connect) OC=${A[$((i+1))]:-}; n=$((n+1));; --on-connect=*) OC=${A[$i]#*=}; n=$((n+1));;
    --on-disconnect) OD=${A[$((i+1))]:-}; n=$((n+1));; --on-disconnect=*) OD=${A[$i]#*=}; n=$((n+1));; esac; done
  note "VM 104 qdev-host pid $P exe $(s /proc/$P/exe | cut -c1-16): --on-connect [$OC] --on-disconnect [$OD] ($n callback args)"
  for kv in "S0_OC $OC" "S0_OD $OD"; do k=${kv%% *}; v=${kv#* }
    if [[ $v =~ ^[^[:space:]]+$ ]]; then echo "$k=$v"; else bad "$k [$v] is empty or has a space (the sequence passes it unquoted)"; fi; done
else bad "VM 104's qdev-host-device@104-gpu0r has no MainPID [$P]: S0's s0-pin104 would STOP"; fi
KL=$(ssh-keygen -F 10.99.0.131 -f /root/.ssh/known_hosts 2>/dev/null | grep -v '^#' | awk '$2 == "ssh-ed25519" { print $3 }')
if [ "$(printf '%s' "$KL" | grep -c '')" = 1 ] && [[ $KL =~ ^[A-Za-z0-9+/]+=*$ ]]; then
  FP=$(printf '10.99.0.131 ssh-ed25519 %s\n' "$KL" | ssh-keygen -l -f - 2>/dev/null | awk '{print $2}')
  [[ $FP =~ ^SHA256:[A-Za-z0-9+/]{43}$ ]] && { echo "GUEST_HOSTKEY=$KL"; echo "GUEST_FP=$FP"; note "guest key: /root/.ssh/known_hosts, $FP"; } \
    || bad "the guest key's fingerprint could not be computed"
else bad "/root/.ssh/known_hosts has $(printf '%s' "$KL" | grep -c '') ed25519 entries for 10.99.0.131 (want exactly 1)"; fi
echo "GUEST_BUILD=$BUILD"; note "GUEST_BUILD from the argument (the coordinator's provenance: R5n lockdiag payload d623a178, loginwindow 'Build: 25G83')"
note "end rc=$((BAD ? 3 : 0))"; exit $((BAD ? 3 : 0))
