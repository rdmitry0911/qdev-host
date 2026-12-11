#!/bin/bash
# l126-seq.sh R2 - lane L126 (2026-12-11): the literal command sequence of the bounded VM 102 stock-0xeeee INTx control
# (B'' runtime part 1), A/B/A/B of SMOKE-28 (A, 776416db) and the main-built B package (4c1c4dd1, qdev-host 3188f8e).
# R2 answers REWORK AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261211T090141Z findings 1-6.  Structure and the S0/hold order
# are reused from L117's reviewed sequence (l117-icons-seq.sh R4, §s0/s1/cutover/exit), minus every isolation step and
# with one package switch per arm.
#   * The controller is the MERGED successor of AppleVirgl lane/l125-stand-102-stop-20261211 (ACPI-stop repair), copied
#     to $K/bin with its inventory helper; both are bound by full SHA-256 at the fresh S0 ($K/params CTL_SHA, INV_SHA)
#     and re-verified before EVERY controller call (`ctl` below).  There is no other controller and no fallback.
#   * Variant A: `ctl lock-take` (L125_LANE=L126) writes lock.claim, lock.owner "L126 <claim>", lock.state=held and the
#     shared record in /root/gl-arm64-lane/STAND-STATE.txt itself; this sequence writes the matching companion record
#     in /root/uvg/STAND-STATE.txt right after it (take) and right after `ctl lock-release` (done).
#   * Every failed step and every failed phase prerequisite writes the durable latch L126.STOP, then read-only triage;
#     every phase entry refuses while L126.STOP or the controller's PANEL.STOP exists.  Phase progress is write-once
#     under $K/phase.  One window deadline; every step after the claim checks it; expiry latches.
# Usage (laptop, root, one phase at a time, each after the previous phase's record was read):
#   l126-seq.sh s0 | s1 | cutover | arm A1|B1|A2|B2 | exit         SEQ_DRY=1 prints a phase's commands, runs nothing
#   l126-seq.sh ctl OP ARGS...      the one checked controller dispatch (digests re-verified, then exec)
#   l126-seq.sh gx NAME             one fixed guest action through `ctl g` (no re-parsed quoting)
set -uo pipefail
PH=${1:-}; ARG=${2:-}
K=/root/uvg/l126; SELF=$K/bin/l126-seq.sh; CTLP=$K/bin/l125-stand.sh; INVP=$K/bin/l125-procinv.py; MON=$K/bin/l126-mon.py
MON_SHA=05f92d129609be7af26932a338a57bdbe25da84ac703acc6d7dfcb39801d3ac7   # l126-mon.py as filed
PKGN_A=main-package-UNIQVGPU-ARM64-qdevea1ad23-qmetal971c11d5b-air5979063-avfa4c6236e-bridge3BA662C3-SMOKE-28
PKGN_B=main-package-UNIQVGPU-ARM64-qdev3188f8e-qmetal4bb0eab1f-airf10ea3a-av64b27456b-bridge3BA662C3-SMOKE-28
TAR_A=/root/uvg/l125-in/$PKGN_A.tar.zst; SHA_A=776416db37836a0b5009e6098cfe1c4e97e0fa76224bd30bf87a1688d2e9be80
TAR_B=/root/uvg/l126-in/$PKGN_B.tar.zst; SHA_B=4c1c4dd1dfa286d18af63300fa8940c588c4cc6c0ab133755485f5d947aeb014
P_A=/opt/uniq-vgpu/$PKGN_A; P_B=/opt/uniq-vgpu/$PKGN_B
TMPL=af093045026c7ee7c0a15fd46916be3595de63d23390abd17db5913e8caf976b                 # qdev/units/qdev-host-disp@.service (A = B)
QDEV_A=d4bfa4a8885cfdeb9be76477e8a3088e00ca39c514447dfd7d1f2d2ee8b9d3dd; QDEV_B=5c768501b9098cd7e8577a120128c27b2160416b168ee32e9be88adbd6941074
CLIENT28=481d0ac1132a070f65a1eb09ddf1b2cb3075449d5148acfa37d284012b7a5ff8              # A's qdev-panelctl: the one status client of all arms
MEM_A="qdev/qdev-host=$QDEV_A qdev/plugins/uniq-vgpu.so=2f52fc1084c2568301c0674e8a9f8c1b9d0b114a7ef30066ec0b14be0aea4e85 qdev/qdev-disp=f3b8ebab1076a1b179c94b475ba16b06e9020698b3bcbde1aaf68442dc090055 qdev/qdev-panelctl=$CLIENT28 qdev/units/qdev-host-disp@.service=$TMPL"
MEM_B="qdev/qdev-host=$QDEV_B qdev/plugins/uniq-vgpu.so=9fdcdb2d4ffc19b94ab5910876f374aceb35f731303c4d7e1ad16b140d3a16e4 qdev/qdev-disp=7fde52b268dfde79fee1c235eda24d932c1e3dfc2074083bdf35ead2a5f770d3 qdev/qdev-panelctl=e800b027e078e5f0d1174df9a0889bad0a6028de08ad2294edf2a98d765fe612 qdev/units/qdev-host-disp@.service=$TMPL"
DD=/etc/systemd/system/qdev-host-device@102-gpu0r.service.d; D63=$DD/63-l125-vm102-displays.conf; D62=$DD/62-l125-vm102-smoke22.conf
U102=qdev-host-device@102-gpu0r; WU=intx-watch-102; WATCH=/root/uvg/intx-watch/intx-watch.py
WATCH_SHA=06d5d2b5aceeccf74ff3a29d8ad4d3eeb60e3ba2a0c26c73c3ce402c7e4d4931            # apple-virgl main scripts/stand/intx-watch
UST=/root/uvg/STAND-STATE.txt
WINDOW_S=7200; ARM_MIN_S=2100     # 120-min hard window; an arm (about 20 min) starts only with 35 min left: 15 min recovery reserve
SEQLOG=$K/seq.log; ISTOP=$K/L126.STOP; PSTOP=$K/PANEL.STOP; PD=$K/phase; DL=$PD/deadline; CHKDL=0; AD=$K/arms
ts(){ date -u +%FT%TZ; }
pv(){ [ "${SEQ_DRY:-0}" = 1 ] && [ ! -r "$K/params" ] && { echo "<$1>"; return 0; }   # dry print: the S0-bound name
  awk -F= -v k="$1" '$1==k{print substr($0,length(k)+2); f=1} END{exit !f}' "$K/params" 2>/dev/null; }   # S0-bound values
slog(){ [ "${SEQ_DRY:-0}" = 1 ] || printf '%s SEQ %s: %s\n' "$(ts)" "$PH" "$*" >> "$SEQLOG"; }
latch(){ [ -e "$ISTOP" ] && return 0; printf '%s seq %s: %s\n' "$(ts)" "$PH" "$1" > "$ISTOP.tmp.$$" && sync "$ISTOP.tmp.$$" && mv "$ISTOP.tmp.$$" "$ISTOP" \
  || echo "LATCH WRITE FAILED" >&2; }
cok(){ [ "$(sha256sum < "$CTLP" 2>/dev/null | cut -c1-64)" = "$(pv CTL_SHA)" ] && [ "$(sha256sum < "$INVP" 2>/dev/null | cut -c1-64)" = "$(pv INV_SHA)" ] \
  && [ "$(sha256sum < "$MON" 2>/dev/null | cut -c1-64)" = "$MON_SHA" ]; }
facts(){ echo "FACTS $(ts) (read-only; no bound object runs)"
  for f in "$ISTOP" "$PSTOP" /root/gl-arm64-lane/lock.state /root/gl-arm64-lane/lock.owner "$K/lock.claim" "$K/panelctl.pin" "$K/seat.held"; do
    printf '%s: %s\n' "$f" "$(head -c 300 "$f" 2>/dev/null | tr '\n' ' ' || echo '<absent>')"; done
  ls -l "$PD" "$DD" 2>&1; timeout 10 qm status 102 2>&1; timeout 10 systemctl is-active $WU 2>&1
  for u in $U102 qdev-host-device@104-gpu0r v-aux-seat; do printf '%s %s\n' "$u" "$(timeout 10 systemctl is-active "$u" 2>&1)"; done; }
triage(){ # durable latch first, then read-only only; the run-owned workload and watcher are stopped (finding 5, path 2)
  latch "$1"; slog "STOP ($1): latched $ISTOP"
  timeout 20 systemctl stop $WU l126-serial-102 >> "$SEQLOG" 2>&1   # the run-owned read-only watcher and serial reader; evidence stays
  if cok; then for o in stop-show "state 104" inventory; do env L125_K=$K L125_LANE=L126 "$CTLP" $o >> "$SEQLOG" 2>&1; done
  else slog "a bound object does not hash to its S0 pin: direct facts only"; facts >> "$SEQLOG" 2>&1; fi
  echo "STOP: $1 (latched; claim kept; read-only triage in $SEQLOG; the coordinator decides recovery)"; exit 4; }
step(){ # the literal command; its rc decides
  if [ "${SEQ_DRY:-0}" = 1 ]; then printf '%s\n' "$*"; return 0; fi
  cok || triage "a bound object changed (before: $*)"
  if [ "$CHKDL" = 1 ]; then [ "$(date +%s)" -lt "$(cat "$DL" 2>/dev/null || echo 0)" ] || triage "window deadline passed (before: $*)"; fi
  slog "$*"; bash -c "$*"; local r=$?; slog "rc=$r"
  [ $r = 0 ] || triage "$* -> rc $r"; }
entry(){ if [ "${SEQ_DRY:-0}" = 1 ]; then echo "ENTRY $PH: refuse if $ISTOP or $PSTOP exists"; return 0; fi
  if [ -e "$ISTOP" ] || [ -e "$PSTOP" ]; then echo "REFUSE $PH: a latch exists"; exit 3; fi
  mkdir -p "$PD" "$AD" || { latch "mkdir"; exit 4; }; slog "entry ${ARG:+$ARG }(no latch)"; }
mark(){ step "(set -C; echo \"$2 \$(date -u +%FT%TZ)\" > $PD/$1)"; }
C="$SELF ctl"

# fixed guest actions (finding 6): run only through the controller's admitted g op; outputs land in the controller's K
gx(){ local T
  case $1 in
    tools)   T='/usr/bin/shasum -a 256 /usr/bin/osascript /usr/bin/pmset /usr/bin/caffeinate /usr/bin/log /bin/date /usr/bin/awk /usr/sbin/ioreg /usr/bin/kmutil';;
    id)      T='/usr/bin/sw_vers -buildVersion; /usr/sbin/sysctl -n kern.bootsessionuuid; /usr/sbin/sysctl -n kern.boottime; /sbin/ifconfig -a | /usr/bin/awk "/ether/{print \$2}"';;
    drv)     T='/usr/bin/kmutil showloaded --list-only 2>/dev/null | /usr/bin/grep -i -E "paravirt|virgl|uniq"; echo BRIDGE_LOADED=$(/usr/bin/kmutil showloaded --list-only 2>/dev/null | /usr/bin/grep -c -i -E "virgl|uniq"); /usr/sbin/ioreg -r -c AppleParavirtGPU -d 1 -l | /usr/bin/grep -E "\"(device-id|vendor-id|IOInterruptSpecifiers|IOInterruptControllers|IOName)\""';;
    pred)    T='/usr/bin/log show --style compact --last boot --predicate "process == \"kernel\" AND eventMessage CONTAINS[c] \"paravirt\"" | /usr/bin/awk "NR==1{h=(\$0 ~ /^Timestamp/)} NR>1{n++} END{print \"HDR=\" h+0 \" N=\" n+0}"';;
    burst)   T='/usr/bin/osascript -e "set t0 to current date" -e "tell application \"Finder\"" -e "repeat while ((current date) - t0) < 60" -e "set w to make new Finder window to (path to applications folder)" -e "set current view of w to icon view" -e "delay 0.3" -e "close w" -e "end repeat" -e "end tell"';;
    sleep)   T='/usr/bin/pmset displaysleepnow';;
    wake)    T='/usr/bin/caffeinate -u -t 5';;
    rt)      T='/usr/bin/true';;
    wsrep)   T='/usr/bin/find /Library/Logs/DiagnosticReports "$HOME/Library/Logs/DiagnosticReports" -iname "*WindowServer*" -newermt "$(/bin/date -r '"$2"' "+%Y-%m-%d %H:%M:%S")" 2>/dev/null | /usr/bin/wc -l | /usr/bin/awk "{print \"NEW_WS_REPORTS=\" \$1}"';;
    *) echo "gx: unknown $1"; exit 2;;
  esac
  cok || { echo "gx: a bound object changed"; exit 4; }
  exec env L125_K=$K L125_LANE=L126 GT="${GT:-60}" "$CTLP" g "$T"; }

case $PH in
ctl)  shift; cok || { echo "ctl: a bound object does not hash to its S0 pin"; exit 4; }
      exec env L125_K=$K L125_LANE=L126 "$CTLP" "$@";;
gx)   shift; gx "$@";;
s0)  # read-only; writes only under $K (L117 seq §s0 order; finding 4).  VM 102 stopped.  $K/params written from the
     # coordinator's pre-window record before this phase: CTL_SHA INV_SHA DROPIN62_S0 ENV102_S0 CONF102_S0 CLIENT_S0
     # S0_OC S0_OD GUEST_FP GUEST_BUILD
  entry
  for k in CTL_SHA INV_SHA DROPIN62_S0 ENV102_S0 CONF102_S0 CLIENT_S0 S0_OC S0_OD GUEST_FP GUEST_BUILD; do
    [ "${SEQ_DRY:-0}" = 1 ] || pv $k > /dev/null || { echo "params: $k missing"; exit 2; }; done
  step "[ ! -e $PD/s0.done ] && [ ! -e $PD/s1.done ]"
  step "for t in socat ss flock timeout sha256sum zstd journalctl qm python3 systemd-run ssh-keyscan ssh-keygen; do command -v \$t >/dev/null || { echo MISSING \$t; exit 1; }; done"
  step "[ \"\$(cat /root/gl-arm64-lane/lock.state)\" = released ] && [ ! -e /root/gl-arm64-lane/lock.owner ] && flock -n -o /root/uvg/.stand-102.lock true"
  step "[ \"\$(qm status 102)\" = 'status: stopped' ] && [ \"\$(sha256sum < $D62 | cut -c1-64)\" = $(pv DROPIN62_S0) ] && [ ! -e $D63 ] && [ ! -e $DD/64-l117-isolation.conf ] && [ ! -e /etc/v-aux/seat.conf ]"
  step "[ \"\$(sha256sum < /etc/qdev-host/units/102-gpu0r.env | cut -c1-64)\" = $(pv ENV102_S0) ] && [ \"\$(sha256sum < /etc/pve/qemu-server/102.conf | cut -c1-64)\" = $(pv CONF102_S0) ]"
  step "! grep -q QDEV_DISPLAY_ /etc/qdev-host/units/102-gpu0r.env && ! systemctl show -p Environment $U102 | grep -q QDEV_DISPLAY_ && [ ! -e $DD/90-l125-display-env.conf ]"   # finding 5: both expansions empty
  step "[ \"\$(systemctl is-active qdev-host-device@103-gpu0r)\" != active ] && [ \"\$(qm status 103)\" = 'status: stopped' ] && [ ! -e /etc/systemd/system/qdev-host-device@104-gpu0r.service.d/55-uniq-vgpu-panel-failover.conf ]"
  step "[ \"\$(sha256sum < $WATCH | cut -c1-64)\" = $WATCH_SHA ] && ! systemctl is-active -q $WU"
  step "$C s0-units"
  step "systemctl cat $U102 qdev-host-device@103-gpu0r qdev-host-device@104-gpu0r v-aux-seat > $K/s0.txt && cat /etc/qdev-host/units/104-gpu0r.env >> $K/s0.txt"
  step "$C s0-pin104 $(pv S0_OC) $(pv S0_OD)"
  step "$C s0-pin102"
  # finding 6: the stock control tuple, pinned at S0 (read-only): VM config, QEMU binary/package, the command line qm
  # would run, every firmware/DT/ROM file it names (sha256), and the disk chain (qemu-img info -U, stat identity)
  step "qm config 102 > $K/s0-qm-config.txt && qm showcmd 102 --pretty > $K/s0-showcmd.txt && dpkg-query -W pve-qemu-kvm > $K/s0-qemu-pkg.txt && sha256sum /usr/bin/qemu-system-aarch64 > $K/s0-qemu-sha.txt"
  step "grep -o -E '(file|romfile|bios|dtb)=[^,\" ]+|-(bios|dtb) [^ ]+' $K/s0-showcmd.txt | sed -E 's/^(file|romfile|bios|dtb)=//; s/^-(bios|dtb) //' | sort -u > $K/s0-files.txt && while read -r f; do case \$f in /dev/*|*.qcow2|*.raw|*.img) stat -L -c '%n %s %Y %i' \"\$f\";; /*) sha256sum \"\$f\";; esac; done < $K/s0-files.txt > $K/s0-tuple.txt"
  step "for d in \$(grep -o -E 'file=[^,\" ]+\\.(qcow2|raw|img)' $K/s0-showcmd.txt | sed 's/^file=//'); do qemu-img info -U --backing-chain --output=json \"\$d\"; done > $K/s0-disk-chain.json"
  step "grep -q -E '^serial0: socket' $K/s0-qm-config.txt && echo serial=socket > $K/s0-serial.txt || echo serial=none > $K/s0-serial.txt"
  step "find / -xdev \\( -name '*panelctl*' -o -name 'qdev-host-select*' \\) -not -path '/proc/*' -type f -exec sha256sum {} + > $K/client-copies.txt && awk '{print \$1}' $K/client-copies.txt | sort -u > $K/client-shas.txt"
  step "grep -rl -a -e qdev-panelctl -e 'panel take' -e 'panel status' -e 'panel release' -e 'control.sock' /usr/local/bin /usr/local/sbin /usr/lib/uniq-vgpu /usr/libexec /usr/lib/systemd/system /etc/systemd /etc/udev /lib/udev/rules.d /root/uvg/*.sh 2>/dev/null > $K/callers.txt; true"
  step "$C inventory"
  step "[ ! -e /etc/v-aux/seat.conf ] && $C seat-pin"
  step "[ \"\$(sha256sum < /usr/local/bin/qdev-panelctl | cut -c1-64)\" = $(pv CLIENT_S0) ] && $C pin-client /usr/local/bin/qdev-panelctl $(pv CLIENT_S0) pre"
  step "$C state 104"
  step "$C holders s0"
  step "$C precheck $TAR_A $SHA_A SHA256SUMS $MEM_A"
  mark s0.done "s0 recorded"
  echo "S0 recorded: review $K/callers.txt, $K/s0.txt and the $K/s0-* tuple pins before s1";;
s1)  # claim + companion record, the one window deadline, run dir, both packages staged (finding 5: archive-verified)
  entry
  step "[ -e $PD/s0.done ] && [ ! -e $PD/s1.done ]"
  step "$C lock-take 'VM 102 L126 B-double-prime INTx control (A/B/A/B SMOKE-28 vs main 3188f8e)'"
  step "printf '%s L126: take; VM 102 claimed by the L126 stand controller (lock.state=held, lock.owner L126 %s); window %s s\n' \"\$(date -u +%FT%TZ)\" \"\$(cat $K/lock.claim)\" $WINDOW_S >> $UST"
  step "(set -C; echo \$(( \$(date +%s) + $WINDOW_S )) > $DL)"; CHKDL=1
  step "$C run-new"
  step "[ \"\$(sha256sum < $TAR_B | cut -c1-64)\" = $SHA_B ] && [ \"\$(sha256sum < $TAR_A | cut -c1-64)\" = $SHA_A ]"
  step "$C precheck $TAR_B $SHA_B SHA256SUMS $MEM_B"
  step "$C stage $TAR_A $SHA_A SHA256SUMS $MEM_A"      # an existing $P_A is reused only if stage_verify proves it is exactly the tar
  step "$C stage $TAR_B $SHA_B SHA256SUMS $MEM_B"
  mark s1.done "s1 claimed and staged";;
cutover)  # seat hold, drain, both 63 files preserved, units, client, KNOWN (L117 seq §cutover order; findings 4, 5)
  entry; CHKDL=1
  step "[ -e $PD/s1.done ] && [ ! -e $PD/cutover.done ]"
  step "$C seat-hold"                                   # /etc/v-aux/seat.conf (no-op SWITCH_CMD) through manifest group seat
  step "$C drain"
  step "$C mk-gpu0r-dropin $P_A && R=\$(cat $K/current-run) && cp \$R/63-l125-vm102-displays.conf $K/63-A.conf && cp \$R/dropin.diff $K/63-A.diff"
  step "$C mk-gpu0r-dropin $P_B && R=\$(cat $K/current-run) && cp \$R/63-l125-vm102-displays.conf $K/63-B.conf && cp \$R/dropin.diff $K/63-B.diff"
  step "for x in A B; do [ \"\$(grep -c '^[<>]' $K/63-\$x.diff)\" = 2 ]; done && grep -q -F '$P_A/qdev/qdev-host ' $K/63-A.conf && grep -q -F '$P_B/qdev/qdev-host ' $K/63-B.conf && sha256sum $K/63-A.conf $K/63-B.conf $K/63-A.diff $K/63-B.diff > $K/63-files.sha"
  step "[ \"\$(sha256sum < $D62 | cut -c1-64)\" = $(pv DROPIN62_S0) ] && cp $D62 $K/62-s0.conf"   # the argv oracle (finding 5)
  step "$C mf-put units $K/63-A.conf $D63 644"
  step "$C mf-rm units $D62"
  step "$C mf-put client $P_A/qdev/qdev-panelctl /usr/local/bin/qdev-panelctl 755 replace"
  step "$C pin-client /usr/local/bin/qdev-panelctl $CLIENT28"
  step "$C daemon-reload"
  step "$C state 104"
  step "systemctl cat $U102 > $K/cutover-unit.txt"
  mark cutover.done "63 = A installed, 62 removed, client $CLIENT28 pinned";;
arm)  # one arm: A1 (its 63 was put at cutover), then B1, A2, B2; one restart per arm (findings 1, 2, 3, 5, 6)
  case $ARG in A1|A2) PK=A; P=$P_A; QX=$QDEV_A;; B1|B2) PK=B; P=$P_B; QX=$QDEV_B;; *) echo "arm A1|B1|A2|B2"; exit 2;; esac
  entry; CHKDL=1; A=$AD/$ARG
  NEXT=none; for x in A1 B1 A2 B2; do [ -e "$PD/arm-$x.done" ] || { NEXT=$x; break; }; done
  case $ARG in B1) M="--match $AD/A1/mon-PH.json";; B2) M="--match $AD/A2/mon-PH.json --match $AD/A1/mon-PH.json";; *) M="";; esac
  step "[ -e $PD/cutover.done ] && [ $NEXT = $ARG ] && [ ! -e $PD/arm-$ARG.slot ] && [ \$(( \$(cat $DL) - \$(date +%s) )) -ge $ARM_MIN_S ] && mkdir $A"
  # the package switch: replace 63 through the units manifest, reload, before this arm's one restart
  [ "$ARG" = A1 ] || step "$C mf-put units $K/63-$PK.conf $D63 644 replace && $C daemon-reload"
  step "[ \"\$(sha256sum < $D63 | cut -c1-64)\" = \"\$(sha256sum < $K/63-$PK.conf | cut -c1-64)\" ] && [ ! -e $D62 ] && [ \"\$(systemctl show -p NeedDaemonReload --value $U102)\" = no ]"
  step "$C state 104"
  step "[ \"\$(qm status 103)\" = 'status: stopped' ] && [ \"\$(systemctl is-active qdev-host-device@103-gpu0r)\" != active ]"   # finding 3: read, never changed
  step "[ \"\$(cat $K/panelctl.pin)\" = '/usr/local/bin/qdev-panelctl $CLIENT28 new' ] && ! systemctl is-active -q $WU && (set -C; date +%s > $PD/arm-$ARG.slot)"
  step "$C restart $QX"
  # bind the live process and its loaded package to this arm (finding 5), and the route (C1, finding 2)
  step "PID=\$(systemctl show -p MainPID --value $U102) && [ \"\$PID\" -gt 1 ] && [ \"\$(sha256sum < /proc/\$PID/exe | cut -c1-64)\" = $QX ] && [ \"\$(readlink /proc/\$PID/exe)\" = $P/qdev/qdev-host ] && grep -q -F '$P/qdev/plugins/uniq-vgpu.so' /proc/\$PID/maps && grep -q -F '$P/lib/libmlapi.so' /proc/\$PID/maps && echo \"\$PID \$(awk '{print \$22}' /proc/\$PID/stat) \$(date +%s)\" > $A/arm.pin"
  step "python3 -I $MON argv --dropin $K/62-s0.conf --pkg $P --pid \$(cut -d' ' -f1 $A/arm.pin) > $A/argv.txt 2>&1"
  step "systemd-run --unit=$WU --collect --quiet -p Nice=10 -p CPUQuota=10% $WATCH --vmid 102 --out $A/intx-watch --marker $A/INTX-WATCH.marker"
  # bounded serial capture when S0 found a serial socket (read-only socat -u); else liveness = QEMU PID (watcher) + guest probes
  step "grep -q serial=none $K/s0-serial.txt || systemd-run --unit=l126-serial-102 --collect --quiet -p RuntimeMaxSec=1800 socat -u UNIX-CONNECT:/var/run/qemu-server/102.serial0 OPEN:$A/serial.log,creat,append"
  step "for i in \$(seq 120); do grep -q -E \"start vm=102 .*qdev_host_pid=\$(cut -d' ' -f1 $A/arm.pin) .*intid=[0-9]+\" $A/intx-watch/watch.log 2>/dev/null && break; sleep 1; done; grep -o -E 'intid=[0-9]+ \\([^)]*\\)' $A/intx-watch/watch.log > $A/intid.txt"
  step "sleep 60"                                       # login-window/autologin settle
  # finding 6: guest identity, stock driver with the bridge disabled, tool hashes (pinned at the first boot), predicate
  step "$SELF gx id > $A/guest-id.txt && grep -o -E 'sec = [0-9]+' $A/guest-id.txt | head -1 | awk '{print \$3}' > $A/guest-boot-epoch && [ -s $A/guest-boot-epoch ] && [ \"\$(head -1 $A/guest-id.txt)\" = $(pv GUEST_BUILD) ] && [ \"\$(ssh-keyscan -t ed25519 10.99.0.131 2>/dev/null | ssh-keygen -lf - | awk '{print \$2}')\" = $(pv GUEST_FP) ] && grep -q -i \"\$(qm config 102 | grep -o -i -E 'virtio=[0-9a-f:]{17}' | head -1 | cut -d= -f2)\" $A/guest-id.txt"
  step "$SELF gx drv > $A/guest-drv.txt && grep -q 'BRIDGE_LOADED=0' $A/guest-drv.txt && grep -q -i 'paravirt' $A/guest-drv.txt && grep -q -i -E '\"device-id\" = <eeee' $A/guest-drv.txt"
  step "$SELF gx tools > $A/guest-tools.txt && { [ -e $K/guest-tools.pin ] || cp $A/guest-tools.txt $K/guest-tools.pin; } && cmp -s $A/guest-tools.txt $K/guest-tools.pin"
  step "$SELF gx pred > $A/guest-pred.txt && grep -q -E 'HDR=1 N=[1-9]' $A/guest-pred.txt"
  # C1 for the current process: the route transition line, live stats route, the watcher's enabled INTID
  step "PID=\$(cut -d' ' -f1 $A/arm.pin); journalctl -q -o cat _SYSTEMD_UNIT=$U102.service _PID=\$PID | grep -F 'irq: the client now triggers intx' > $A/c1-route.txt && printf 'stats\n' | timeout 5 socat -t 3 - UNIX-CONNECT:/run/qdev-host/102-gpu0r/control.sock > $A/c1-stats.txt && grep -q 'intx_trigger_index=intx' $A/c1-stats.txt"
  step "for i in \$(seq 70); do grep -q -E ' hb irqs=' $A/intx-watch/watch.log && break; sleep 1; done; grep -E ' hb irqs=' $A/intx-watch/watch.log | tail -1 > $A/c1-hb.txt && grep -q -E 'vgic=[01]{3}1' $A/c1-hb.txt"   # PLAEHCG: E=1
  for c in 1 2; do
    MM=${M//PH/burst$c}
    step "PIN=(\$(cat $A/arm.pin)); python3 -I $MON phase --armdir $A --arm $ARG --phase burst$c --seconds 70 --pid \${PIN[0]} --pstart \${PIN[1]} --seq $SELF --since \$(date +%s) $MM & M1=\$!; sleep 3; GT=90 $SELF gx burst > $A/burst$c.out 2>&1; echo \"burst rc=\$?\" >> $A/burst$c.out; wait \$M1"
    MM=${M//PH/idle$c}
    step "PIN=(\$(cat $A/arm.pin)); python3 -I $MON phase --armdir $A --arm $ARG --phase idle$c --seconds 120 --pid \${PIN[0]} --pstart \${PIN[1]} --seq $SELF --since \$(date +%s) $MM"
    step "$C shot $ARG-pre-sleep$c && $SELF gx sleep && sleep 10 && { $C shot $ARG-sleep$c || printf 'frame\n' | timeout 5 socat -t 3 - UNIX-CONNECT:/run/qdev-host/102-gpu0r/control.sock > $A/sleep$c-frame.txt; }"
    MM=${M//PH/sleep$c}
    step "PIN=(\$(cat $A/arm.pin)); python3 -I $MON phase --armdir $A --arm $ARG --phase sleep$c --seconds 110 --pid \${PIN[0]} --pstart \${PIN[1]} --seq $SELF --since \$(date +%s) $MM"
    # C4 per wake: a 10 s guest round-trip, the wake frame captured and different from the sleep frame, no new WS report
    step "$SELF gx wake && s=\$(date +%s.%N) && GT=10 $SELF gx rt && echo \"rt_s=\$(echo \"\$(date +%s.%N) - \$s\" | bc)\" > $A/wake$c-rt.txt && sleep 5 && $C shot $ARG-wake$c && ! cmp -s $K/run-$ARG-wake$c-half.png $K/run-$ARG-sleep$c-half.png 2>/dev/null && $SELF gx wsrep \$(cat $A/guest-boot-epoch) > $A/wake$c-wsrep.txt && grep -q 'NEW_WS_REPORTS=0' $A/wake$c-wsrep.txt"
    MM=${M//PH/postwake$c}
    step "PIN=(\$(cat $A/arm.pin)); python3 -I $MON phase --armdir $A --arm $ARG --phase postwake$c --seconds 60 --pid \${PIN[0]} --pstart \${PIN[1]} --seq $SELF --since \$(date +%s) $MM"
  done
  # collect, then stop and reap the owned watcher before any next restart (finding 2)
  step "$C ourlog \"\$(date -u -d @\$(cut -d' ' -f3 $A/arm.pin) '+%F %T')\" arm-$ARG && $C guestlog $ARG \$(cat $A/guest-boot-epoch)"   # guest boot epoch (finding 6)
  step "python3 -I $MON score --armdir $A > $A/score.txt"
  step "systemctl stop $WU l126-serial-102 2>/dev/null; for i in \$(seq 20); do systemctl is-active -q $WU || systemctl is-active -q l126-serial-102 || break; sleep 1; done; ! systemctl is-active -q $WU && ! systemctl is-active -q l126-serial-102 && [ ! -e $A/INTX-WATCH.marker ]"
  step "$C state 104"
  mark arm-$ARG.done "arm $ARG collected";;
exit)  # normal exit, path 1 of finding 5; after a latch only once the coordinator has archived it
  entry
  step "[ -e $PD/s1.done ] && [ ! -e $PD/exit.done ] && ! systemctl is-active -q $WU"
  step "$C stop-show"
  step "$C state 104"
  step "$C restart stopped"                             # the merged ACPI-stop controller: guarded qm stop fallback
  step "[ \"\$(qm status 102)\" = 'status: stopped' ] && [ \"\$(systemctl show -p MainPID --value $U102)\" = 0 ] && $C inventory > $K/exit-inventory.txt && ! grep -q -F 'control=/run/qdev-host/102-gpu0r/control.sock' $K/exit-inventory.txt"
  step "$C mf-rollback units"                           # newest first: 63 B->A->B->A replaces, then 63 removed, 62 restored
  step "$C daemon-reload"
  step "$C mf-rollback client"
  step "$C mf-rollback seat"
  step "$C pin-client /usr/local/bin/qdev-panelctl $(pv CLIENT_S0) pre"
  step "$C state 104"
  step "[ \"\$(sha256sum < $D62 | cut -c1-64)\" = $(pv DROPIN62_S0) ] && [ ! -e $D63 ] && [ \"\$(qm status 102)\" = 'status: stopped' ] && [ ! -e /etc/v-aux/seat.conf ] && [ \"\$(sha256sum < /usr/local/bin/qdev-panelctl | cut -c1-64)\" = $(pv CLIENT_S0) ] && [ \"\$(sha256sum < /etc/pve/qemu-server/102.conf | cut -c1-64)\" = $(pv CONF102_S0) ]"
  step "$C lock-release 'L126 VM 102 INTx control done; VM 102 stopped, 62 restored, seat and client restored.'"
  step "printf '%s L126: done; VM 102 stopped, handed-over state verified, claim released (flock free).\n' \"\$(date -u +%FT%TZ)\" >> $UST"
  mark exit.done "exit: handed over";;
*) echo "usage: l126-seq.sh s0|s1|cutover|arm A1|B1|A2|B2|exit | ctl OP... | gx NAME"; exit 2;;
esac
