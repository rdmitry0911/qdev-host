#!/bin/bash
# l126-seq.sh R3 - lane L126 (2026-12-11): the literal command sequence of the bounded VM 102 stock-0xeeee INTx control
# (B'' runtime part 1), A/B/A/B of SMOKE-28 (A, 776416db) and the main-built B package (4c1c4dd1, qdev-host 3188f8e).
# R3 answers REWORK AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261211T092719Z findings 1-6 (R2 answered 090141Z).  Structure and
# the S0/hold order are L117's reviewed sequence (l117-icons-seq.sh, s0/s1/cutover/exit); guest ssh is L117 R4's pinned
# gssh (l117-icons-arm.sh, R4 finding 3).
#   * Controller: AppleVirgl main 36e3bb49fa evidence/runs/l125-hdmi-display1-stand/l125-stand.sh (the merged ACPI-stop
#     successor) and its l125-procinv.py, copied to $K/bin and bound by full SHA-256 constants below; re-verified before
#     every controller call and every step.  `ctl` dispatches only the ops this sequence uses.
#   * Ownership (finding 1).  This lane starts exactly two kinds of units, each with a per-arm name and RuntimeMaxSec, and
#     records each launch's InvocationID under the arm (own-watch, own-serial); STOP and cleanup stop only a recorded
#     invocation that is still the unit's current one.  The shared intx-watch-102 is never started or stopped: found at
#     S0 it is a conflict and S0 ends in read-only triage.  The arm monitor is this sequence's own child (exact PID).
#   * Budget (finding 1).  The deadline is fixed at claim acquisition (T0 read right before lock-take, written right
#     after it).  Before the exit phase every step's cap is min(its own cap, deadline - EXIT_RESERVE_S - now): a step
#     that would eat the exit reserve is cut and latched, so the controller's guarded stop (RESTART_S for the exit
#     restart) and the manifest rollback keep EXIT_RESERVE_S.  Restart budgets are passed as RESTART_S.
#   * STOP (findings 1, 2).  A failed step, a cap, a budget overrun, the arm monitor's MON.STOP (polled every second; a
#     guest or evidence step in flight is cancelled by its process group) -> the durable latch L126.STOP, then triage:
#     the monitor ended, the recorded invocations stopped, the bound PID's journal collected, read-only controller
#     facts (state 104 only once 104 is pinned: it latches without a pin).  The claim is kept.  The exit phase runs
#     after an L126.STOP when the controller is clear; PANEL.STOP or 104 drift keeps the claim for the coordinator.
#   * Guest access (finding 4).  Only gssh: ssh -F /dev/null with StrictHostKeyChecking=yes against the window file
#     $K/guest.known_hosts, pinned at S0 from the coordinator's GUEST_HOSTKEY whose fingerprint must be GUEST_FP; the
#     presented key is compared at every arm (keyseen); the guest payload is delimited by L126-BEGIN/L126-END lines
#     with the guest command's own rc; every parser reads only the lines between them.
# Usage (laptop, root, one phase at a time, each after the previous phase's record was read):
#   l126-seq.sh s0 | s1 | cutover | arm A1|B1|A2|B2 | exit | final     SEQ_DRY=1 prints a phase's commands, runs nothing
#   l126-seq.sh ctl OP ARGS...      the checked controller dispatch;   l126-seq.sh gx NAME [ARG...]   one guest action
set -uo pipefail
PH=${1:-}; ARG=${2:-}
# ==== host constants: the offline doubles substitute this block and nothing else ====
K=/root/uvg/l126
CTL_SHA=086b140a34073acaebb25c22b75c27728e51e7788af416cc1fc5877d0944aa04   # AppleVirgl main 36e3bb49fa l125-stand.sh
INV_SHA=f0bd97456307dcf080e4217f987cce9915173385b9a93df95fa139817f2e6db1   # its l125-procinv.py
MON_SHA=25e28da160195f3ef63f953e084e7dceb3012fa27fa0dfecf4fd968d8d6b21bb   # l126-mon.py R3
WATCH=/root/uvg/intx-watch/intx-watch.py
WATCH_SHA=06d5d2b5aceeccf74ff3a29d8ad4d3eeb60e3ba2a0c26c73c3ce402c7e4d4931   # apple-virgl main scripts/stand/intx-watch
LANED=/root/gl-arm64-lane; UST=/root/uvg/STAND-STATE.txt; FLOCKF=/root/uvg/.stand-102.lock
DD=/etc/systemd/system/qdev-host-device@102-gpu0r.service.d; DD104=/etc/systemd/system/qdev-host-device@104-gpu0r.service.d
ENV102=/etc/qdev-host/units/102-gpu0r.env; ENV104=/etc/qdev-host/units/104-gpu0r.env; CONF102=/etc/pve/qemu-server/102.conf
SEATCONF=/etc/v-aux/seat.conf; PANELCTL=/usr/local/bin/qdev-panelctl; OWNERF=/run/qdev-host/display-owner
C102=/run/qdev-host/102-gpu0r/control.sock; QSERIAL=/var/run/qemu-server/102.serial0
OPT=/opt/uniq-vgpu; TARDA=/root/uvg/l125-in; TARDB=/root/uvg/l126-in
GKEY=/root/.ssh/osxpve_ed25519; GIP=10.99.0.131; GUSER=dima; GBR=vmbr1
WINDOW_S=9600; ARM_NEED_S=1800; EXIT_RESERVE_S=1500; RESTART_MIN_S=600; EXIT_RESTART_S=700
PH_BURST=70; PH_IDLE=120; PH_SLEEP=110; PH_POST=60; SETTLE_S=60; SLEEP_WAIT_S=10; WAKE_WAIT_S=5; BURST_S=60; READY_S=200
FIND_ROOT=/; CALLER_DIRS="/usr/local/bin /usr/local/sbin /usr/lib/uniq-vgpu /usr/libexec /usr/lib/systemd/system /etc/systemd /etc/udev /lib/udev/rules.d"
CALLER_GLOB="/root/uvg/*.sh"
MON_X=""
PKGN_A=main-package-UNIQVGPU-ARM64-qdevea1ad23-qmetal971c11d5b-air5979063-avfa4c6236e-bridge3BA662C3-SMOKE-28
PKGN_B=main-package-UNIQVGPU-ARM64-qdev3188f8e-qmetal4bb0eab1f-airf10ea3a-av64b27456b-bridge3BA662C3-SMOKE-28
TAR_A=$TARDA/$PKGN_A.tar.zst; SHA_A=776416db37836a0b5009e6098cfe1c4e97e0fa76224bd30bf87a1688d2e9be80
TAR_B=$TARDB/$PKGN_B.tar.zst; SHA_B=4c1c4dd1dfa286d18af63300fa8940c588c4cc6c0ab133755485f5d947aeb014
P_A=$OPT/$PKGN_A; P_B=$OPT/$PKGN_B
TMPL=af093045026c7ee7c0a15fd46916be3595de63d23390abd17db5913e8caf976b                 # qdev/units/qdev-host-disp@.service (A = B)
QDEV_A=d4bfa4a8885cfdeb9be76477e8a3088e00ca39c514447dfd7d1f2d2ee8b9d3dd; QDEV_B=5c768501b9098cd7e8577a120128c27b2160416b168ee32e9be88adbd6941074
CLIENT28=481d0ac1132a070f65a1eb09ddf1b2cb3075449d5148acfa37d284012b7a5ff8              # A's qdev-panelctl: the one status client of all arms
MEM_A="qdev/qdev-host=$QDEV_A qdev/plugins/uniq-vgpu.so=2f52fc1084c2568301c0674e8a9f8c1b9d0b114a7ef30066ec0b14be0aea4e85 qdev/qdev-disp=f3b8ebab1076a1b179c94b475ba16b06e9020698b3bcbde1aaf68442dc090055 qdev/qdev-panelctl=$CLIENT28 qdev/units/qdev-host-disp@.service=$TMPL"
MEM_B="qdev/qdev-host=$QDEV_B qdev/plugins/uniq-vgpu.so=9fdcdb2d4ffc19b94ab5910876f374aceb35f731303c4d7e1ad16b140d3a16e4 qdev/qdev-disp=7fde52b268dfde79fee1c235eda24d932c1e3dfc2074083bdf35ead2a5f770d3 qdev/qdev-panelctl=e800b027e078e5f0d1174df9a0889bad0a6028de08ad2294edf2a98d765fe612 qdev/units/qdev-host-disp@.service=$TMPL"
# ==== end host constants ====
SELF=$K/bin/l126-seq.sh; CTLP=$K/bin/l125-stand.sh; INVP=$K/bin/l125-procinv.py; MON=$K/bin/l126-mon.py
D63=$DD/63-l125-vm102-displays.conf; D62=$DD/62-l125-vm102-smoke22.conf
U102=qdev-host-device@102-gpu0r; U103=qdev-host-device@103-gpu0r
SEQLOG=$K/seq.log; ISTOP=$K/L126.STOP; PSTOP=$K/PANEL.STOP; PD=$K/phase; DL=$PD/deadline; AD=$K/arms
KH=$K/guest.known_hosts; KP=$K/guest.hostkey.pin; GID=$K/guest.id
CTL_OPS="stop-show state inventory holders s0-units s0-pin104 s0-pin102 seat-pin pin-client precheck lock-take lock-release run-new stage seat-hold drain mk-gpu0r-dropin mf-put mf-rm mf-show mf-rollback daemon-reload restart shot"
BUDGET=none; A=""; MPID=""; MSTART=""; MONF=""; PID=""; PSTART=""; QPID=""; QSTART=""
DRY=${SEQ_DRY:-0}

# ---- guest commands (fixed text; only a validated epoch or a cycle number is substituted) --------------------------------
read -r -d '' G_ID <<'G'
b=$(/usr/bin/sw_vers -buildVersion) || exit 11
u=$(/usr/sbin/sysctl -n kern.bootsessionuuid) || exit 12
t=$(/usr/sbin/sysctl -n kern.boottime) || exit 13
i=$(/sbin/ifconfig -a) || exit 14
printf 'BUILD=%s\nBOOTUUID=%s\nBOOTTIME=%s\n' "$b" "$u" "$t"
printf '%s\n' "$i" | /usr/bin/grep -E '^[[:space:]]+ether '
G
G_DRV='/usr/bin/kmutil showloaded --list-only 2>&1'
G_IRQGFX='/usr/sbin/ioreg -p IOService -w0 -l -r -n gfx -d 2'
G_IRQMAP='/usr/sbin/ioreg -p IOService -w0 -l -r -n iosurface-mapper -d 2'
G_TOOLS='/usr/bin/shasum -a 256 /usr/bin/osascript /usr/bin/pmset /usr/bin/caffeinate /usr/bin/log /bin/date /usr/bin/find /usr/bin/grep /usr/sbin/ioreg /usr/bin/kmutil /usr/sbin/sysctl /sbin/ifconfig /usr/bin/sw_vers /usr/bin/true'
read -r -d '' G_PRED <<'G'
s=$(/bin/date -r @EPOCH@ '+%Y-%m-%d %H:%M:%S') || exit 15
/usr/bin/log show --style compact --start "$s" --predicate 'process == "kernel" AND eventMessage CONTAINS[c] "paravirt"'
G
read -r -d '' G_TPROBE <<'G'
g=$(/bin/date +%s) || exit 16
s=$(/bin/date -r @EPOCH@ '+%Y-%m-%d %H:%M:%S') || exit 15
printf 'GNOW=%s\n' "$g"
/usr/bin/log show --style compact --start "$s" --predicate 'eventMessage CONTAINS "Host command timeout"'
G
read -r -d '' G_TFINAL <<'G'
s=$(/bin/date -r @EPOCH@ '+%Y-%m-%d %H:%M:%S') || exit 15
/usr/bin/log show --style compact --start "$s" --predicate 'eventMessage CONTAINS "Host command timeout"'
G
read -r -d '' G_ERRLOG <<'G'
s=$(/bin/date -r @EPOCH@ '+%Y-%m-%d %H:%M:%S') || exit 15
/usr/bin/log show --style compact --start "$s" --predicate 'messageType == error OR messageType == fault'
G
read -r -d '' G_WSREP <<'G'
s=$(/bin/date -r @EPOCH@ '+%Y-%m-%d %H:%M:%S') || exit 15
for d in /Library/Logs/DiagnosticReports "$HOME/Library/Logs/DiagnosticReports"; do
  if [ -d "$d" ]; then printf 'DIR %s present\n' "$d"; /usr/bin/find "$d" -maxdepth 1 -type f -iname '*WindowServer*' -newermt "$s"; printf 'FINDRC %s %s\n' "$d" "$?"; else printf 'DIR %s absent\n' "$d"; fi
done
G
read -r -d '' G_BURST <<'G'
/usr/bin/osascript -e 'set t0 to current date' -e 'set n to 0' -e 'tell application "Finder"' -e 'repeat while ((current date) - t0) < @SECS@' -e 'set w to make new Finder window to (path to applications folder)' -e 'set current view of w to icon view' -e 'delay 0.3' -e 'close w' -e 'set n to n + 1' -e 'end repeat' -e 'end tell' -e 'return "BURST_DONE n=" & n'
G
G_SLEEP='/usr/bin/pmset displaysleepnow'
G_WAKE='/usr/bin/caffeinate -u -t 5'
G_RT='/usr/bin/true'

# ---- helpers ----------------------------------------------------------------------------------------------------------------
ts(){ date -u +%FT%TZ; }
pv(){ [ "$DRY" = 1 ] && [ ! -r "$K/params" ] && { echo "<$1>"; return 0; }   # dry print: the S0-bound name
  awk -F= -v k="$1" '$1==k{print substr($0,length(k)+2); f=1} END{exit !f}' "$K/params" 2>/dev/null; }
slog(){ [ "$DRY" = 1 ] || printf '%s SEQ %s%s: %s\n' "$(ts)" "$PH" "${ARG:+ $ARG}" "$*" >> "$SEQLOG"; }
sha(){ local s; s=$(sha256sum < "$1" 2>/dev/null) || return 1; printf '%s' "${s:0:64}"; }
latch(){ [ -e "$ISTOP" ] && { printf '%s seq %s: %s\n' "$(ts)" "$PH" "$1" >> "$ISTOP"; return 0; }
  printf '%s seq %s%s: %s\n' "$(ts)" "$PH" "${ARG:+ $ARG}" "$1" > "$ISTOP.tmp.$$" && sync "$ISTOP.tmp.$$" && mv "$ISTOP.tmp.$$" "$ISTOP" \
    && sync "$K" || echo "LATCH WRITE FAILED" >&2; }
cok(){ [ "$(sha "$CTLP")" = "$CTL_SHA" ] && [ "$(sha "$INVP")" = "$INV_SHA" ] && [ "$(sha "$MON")" = "$MON_SHA" ]; }
pidstart(){ local s; s=$(sed 's/.*) //' "/proc/$1/stat" 2>/dev/null) || return 1; awk '{print $20}' <<<"$s"; }
pstate(){ local s; s=$(sed 's/.*) //' "/proc/$1/stat" 2>/dev/null) || return 1; awk '{print $1}' <<<"$s"; }
alive(){ [ -d "/proc/$1" ] && [ "$(pstate "$1")" != Z ]; }
left(){ local d; d=$(cat "$DL" 2>/dev/null) && [[ $d =~ ^[0-9]+$ ]] || { echo -1; return 0; }; echo $(( d - $(date +%s) )); }
avail(){ case $BUDGET in reserve) echo $(( $(left) - EXIT_RESERVE_S ));; window) left;; *) echo 999999;; esac; }
claimok(){ local c; c=$(cat "$K/lock.claim" 2>/dev/null) && [ -n "$c" ] && [ "$(cat "$LANED/lock.state" 2>/dev/null)" = held ] \
    && [ "$(cat "$LANED/lock.owner" 2>/dev/null)" = "L126 $c" ]; }
# one coherent unit observation (the controller's ushow): each of the five keys exactly once, well formed; sets UA UP UJ UI
ushow(){ local o k v seen=" "; UA="" UP="" UJ="" UI="" USUB=""
  o=$(timeout 10 systemctl show -p ActiveState,SubState,MainPID,Job,InvocationID "$1") || return 1
  while IFS='=' read -r k v; do case "$seen" in *" $k "*) return 1;; esac; seen+="$k "
    case $k in ActiveState) UA=$v;; SubState) USUB=$v;; MainPID) UP=$v;; Job) UJ=$v;; InvocationID) UI=$v;; *) return 1;; esac
  done <<<"$o"
  [ "$(wc -w <<<"$seen")" = 5 ] && [[ $UA =~ ^[a-z-]+$ ]] && [[ $UP =~ ^[0-9]+$ ]] && [[ $UJ =~ ^[0-9]*$ ]] && [[ $UI =~ ^[0-9a-f]*$ ]]; }
ctlx(){ local t=$1; shift   # SECS OP...: the bounded triage call (timeout runs the controller itself, not a shell function)
  timeout "$t" env -u L125_ROOT -u L125_PROC -u L125_INV -u L125_TEST_REC_S L125_K="$K" L125_LANE=L126 "$CTLP" "$@"; }
facts(){ echo "FACTS $(ts) (read-only; no bound object runs)"
  for f in "$ISTOP" "$PSTOP" "$LANED/lock.state" "$LANED/lock.owner" "$K/lock.claim" "$K/panelctl.pin" "$K/seat.held" "$DL"; do
    printf '%s: %s\n' "$f" "$(head -c 300 "$f" 2>/dev/null | tr '\n' ' ' || echo '<absent>')"; done
  for f in "$CTLP" "$INVP" "$MON" "$SELF"; do printf 'sha %s %s\n' "$(sha "$f" || echo '<unreadable>')" "$f"; done
  ls -l "$PD" "$DD" 2>&1; timeout 10 qm status 102 2>&1
  for u in $U102 qdev-host-device@104-gpu0r $U103 v-aux-seat intx-watch-102; do printf '%s %s\n' "$u" "$(timeout 10 systemctl is-active "$u" 2>&1)"; done; }

# ---- ownership (finding 1): only recorded invocations are ever stopped ---------------------------------------------------------
ownrec(){ # NAME UNIT: right after a successful launch, record its invocation under the arm
  [ "$DRY" = 1 ] && { echo "OWNREC $1: record $2's InvocationID and MainPID in $A/own-$1 (active required)"; return 0; }
  ushow "$2" || triage "ownership record: the $2 query failed after its launch (the unit ends by RuntimeMaxSec; not stopped)"
  [ "$UA" = active ] && [ -n "$UI" ] && [ "$UP" -gt 1 ] || triage "$2 is not an active invocation after its launch ($UA $UI $UP)"
  printf '%s %s %s\n' "$2" "$UI" "$UP" > "$A/own-$1.tmp" && mv "$A/own-$1.tmp" "$A/own-$1" || triage "own-$1 write failed"
  slog "owned: $1 = $2 invocation $UI pid $UP"; }
ownstop(){ # FILES...: stop each recorded invocation that is still the unit's current one; anything else is left alone
  local f u i p rc=0 k
  [ "$DRY" = 1 ] && { echo "OWNSTOP: for each own-* record: stop the unit only if its current InvocationID is the recorded one"; return 0; }
  for f in "$@"; do [ -f "$f" ] || continue
    read -r u i p < "$f" || { slog "ownstop: $f unreadable"; rc=1; continue; }
    ushow "$u" || { slog "ownstop: $u query failed: left alone"; rc=1; continue; }
    [ "$UI" = "$i" ] || { slog "ownstop: $u is invocation [$UI], not the recorded $i: not ours, untouched"; continue; }
    case $UA in inactive|failed) slog "ownstop: $u ($i) already $UA"; continue;; esac
    timeout 30 systemctl stop "$u" >> "$SEQLOG" 2>&1; k=$?
    for _ in $(seq 20); do ushow "$u" && { [ "$UI" != "$i" ] || [ "$UA" = inactive ] || [ "$UA" = failed ]; } && break; sleep 1; done
    if ushow "$u" && { [ "$UI" != "$i" ] || [ "$UA" = inactive ] || [ "$UA" = failed ]; }; then slog "ownstop: $u ($i) stopped (rc $k)"
    else slog "ownstop: $u ($i) still $UA after stop rc $k"; rc=1; fi
  done; return $rc; }

# ---- the arm monitor (finding 2): this sequence's child, from readiness through collection ------------------------------------
malive(){ [ -n "$MPID" ] && alive "$MPID" && [ "$(pidstart "$MPID")" = "$MSTART" ]; }
monchk(){ [ -n "$MONF" ] || return 0
  [ -s "$MONF" ] && triage "monitor STOP ($1): $(head -1 "$MONF")"
  malive || triage "the arm monitor (pid $MPID) ended by itself ($1)"; }
monkill(){ [ -n "$MPID" ] || return 0; local i
  : > "$A/MON.END"; for i in $(seq 30); do malive || break; sleep 0.5; done
  malive && { slog "monitor $MPID ignored MON.END: TERM to that exact pid"; kill "$MPID"; }
  wait "$MPID" 2>/dev/null; MPID=""; MONF=""; }
budgetchk(){ [ "$BUDGET" = none ] && return 0; [ "$(avail)" -gt 5 ] || triage "the window budget is spent ($BUDGET: $(left) s to the deadline, exit reserve ${EXIT_RESERVE_S} s)"; }

# ---- triage: latch first; then only this lane's own objects; read-only otherwise ------------------------------------------------
triage(){ local why=$1 o r
  [ "$DRY" = 1 ] && { echo "TRIAGE: $why"; exit 4; }
  [ -n "${IN_TRIAGE:-}" ] && { slog "nested STOP inside triage: $why"; exit 4; }
  IN_TRIAGE=1; latch "$why"; slog "STOP ($why): latched $ISTOP"
  monkill
  ownstop "$AD"/*/own-* || slog "ownstop incomplete (see above)"
  [ -n "$A" ] && [ -f "$A/arm.pin" ] && { jcollect "$A" stop || slog "jcollect at STOP failed"; }
  if cok; then
    for o in stop-show inventory; do ctlx 150 $o >> "$SEQLOG" 2>&1; slog "triage ctl $o rc=$?"; done
    if [ -e "$K/104.pin" ]; then ctlx 150 state 104 >> "$SEQLOG" 2>&1; r=$?; slog "triage ctl state 104 rc=$r"
    else slog "triage: 104 is not pinned yet; state 104 not run (it latches without a pin)"; fi
  else slog "a bound object does not hash to its pin: direct facts only"; facts >> "$SEQLOG" 2>&1; fi
  echo "STOP: $why (latched $ISTOP; claim kept; recorded invocations stopped; read-only triage in $SEQLOG; next: 'exit' if the controller is clear and 104 KNOWN, else the coordinator)"
  exit 4; }

# ---- steps: literal command, bounded, its own process group; rc decides ---------------------------------------------------------
killgrp(){ local i; kill -TERM -- "-$1" 2>/dev/null; for i in 1 2 3 4 5; do alive "$1" || break; sleep 1; done
  kill -KILL -- "-$1" 2>/dev/null; wait "$1" 2>/dev/null; }
# step CAP KIND CMD: KIND c = cancellable (evidence, waits, guest actions: a monitor STOP ends it at once); m = a controller
# mutation (left to finish within its own bounds; its cap is a last resort).  CAP is cut to the budget (avail).
step(){ local cap=$1 kind=$2 l p r t0; shift 2; local cmd="$*"
  if [ "$DRY" = 1 ]; then printf '[cap %ss %s] %s\n' "$cap" "$kind" "$cmd"; return 0; fi
  cok || triage "a bound object changed (before: $cmd)"
  monchk "before: $cmd"
  l=$(avail); [ "$l" -gt 5 ] || triage "the window budget is spent before [$cmd] ($(left) s to the deadline, reserve ${EXIT_RESERVE_S} s)"
  [ "$cap" -le "$l" ] || cap=$l
  slog "$cmd [cap ${cap}s $kind]"; t0=$(date +%s)
  setsid bash -o pipefail -c "$cmd" < /dev/null & p=$!
  while alive "$p"; do
    if [ "$kind" = c ] && [ -n "$MONF" ] && [ -s "$MONF" ]; then killgrp "$p"; triage "monitor STOP during [$cmd]: $(head -1 "$MONF")"; fi
    if [ $(( $(date +%s) - t0 )) -ge "$cap" ]; then killgrp "$p"; triage "the step cap ${cap}s was reached: [$cmd]"; fi
    sleep 0.25; done
  wait "$p"; r=$?; slog "rc=$r ($(( $(date +%s) - t0 )) s)"
  [ $r = 0 ] || triage "[$cmd] -> rc $r"
  monchk "after: $cmd"; }
waitc(){ [ "$DRY" = 1 ] && { echo "WAIT $1 s (cancellable: monitor STOP, budget)"; return 0; }
  local e=$(( $(date +%s) + $1 )); while [ "$(date +%s)" -lt "$e" ]; do monchk "wait"; budgetchk; sleep 1; done; }
pmark(){ [ "$DRY" = 1 ] && { echo "PHASE-MARK $1 $2"; return 0; }
  printf '%s\t%s\t%s\n' "$1" "$2" "$(date +%s.%N)" >> "$A/phases.tsv" || triage "phases.tsv write"; }
phase(){ pmark begin "$1"; waitc "$2"; pmark end "$1"; }
entry(){ # work: no latch at all; exit: PANEL.STOP refuses, an L126.STOP is recorded and the cleanup runs
  [ "$DRY" = 1 ] && { echo "ENTRY $PH ($1): refuse if $PSTOP exists$([ "$1" = work ] && echo " or $ISTOP exists")"; return 0; }
  [ ! -e "$PSTOP" ] || { echo "REFUSE $PH: $PSTOP exists ($(head -1 "$PSTOP")): the claim and evidence stay for coordinator recovery"; exit 3; }
  [ "$1" = exit ] || [ ! -e "$ISTOP" ] || { echo "REFUSE $PH: $ISTOP exists ($(head -1 "$ISTOP")): only 'exit' runs after a STOP"; exit 3; }
  mkdir -p "$PD" "$AD" || { echo "REFUSE $PH: mkdir"; exit 3; }; slog "entry ($1)"; }
mark(){ step 10 c "(set -C; echo \"$2 \$(date -u +%FT%TZ)\" > $PD/$1)"; }
C="$SELF ctl"
jcollect(){ # ARMDIR TAG: the bound PID's journal from this arm's restart slot, with the arm identity in its header
  local d=$1 p ps e q qs s f r; read -r p ps e q qs < "$d/arm.pin" || return 3; s=$(cat "$PD/arm-${d##*/}.slot") || return 3
  f="$d/journal-pid$p-$2.txt"
  { printf '# arm=%s pid=%s pstart=%s qemu=%s qstart=%s since=@%s (restart slot) collected=%s\n' "${d##*/}" "$p" "$ps" "$q" "$qs" "$s" "$(ts)"
    timeout 60 journalctl -q -o short-iso-precise --no-pager "_SYSTEMD_UNIT=$U102.service" "_PID=$p" --since "@$s"; } > "$f"; r=$?
  [ $r = 0 ] && [ "$(wc -l < "$f")" -gt 1 ] || { slog "jcollect $f: rc $r, $(wc -l < "$f") lines (collection failed, not an empty journal)"; return 3; }
  slog "jcollect: $f $(wc -l < "$f") lines"; }

# ---- guest access (finding 4): the fence, the pinned window key, the delimited payload ----------------------------------------
gref(){ echo "REFUSE gx: $*" >&2; exit 3; }
khcheck(){ local fp ks l; read -r fp ks < "$KP" 2>/dev/null || return 1; l=$(cat "$KH" 2>/dev/null) || return 1
  [[ $l =~ ^$GIP\ ssh-ed25519\ [A-Za-z0-9+/]+=*$ ]] && [ "$(wc -l < "$KH")" = 1 ] && [ "$(sha "$KH")" = "$ks" ] \
    && [ "$(ssh-keygen -l -f "$KH" 2>/dev/null | awk '{print $2}')" = "$fp" ]; }
gid_check(){ local ip mac br nm o
  read -r ip mac br < "$GID" 2>/dev/null || gref "no pinned guest identity"
  o=$(timeout 10 qm config 102) || gref "qm config 102 failed"
  nm=$(sed -n 's/^net0: [a-z0-9]*=\([0-9A-Fa-f:]*\),bridge=\([a-z0-9]*\).*/\1 \2/p' <<<"$o")
  [ -n "$nm" ] && [ "$(tr 'A-F' 'a-f' <<<"$nm")" = "$mac $br" ] || gref "VM 102 net0 [$nm] is not the pinned [$mac $br]"
  timeout 5 ping -c 1 -W 2 "$ip" > /dev/null 2>&1 || true      # refreshes the neighbour entry only; the check follows
  o=$(timeout 5 ip neigh show "$ip" dev "$br") || gref "ip neigh failed"
  [ "$(awk '{for(i=1;i<=NF;i++) if($i=="lladdr") print tolower($(i+1))}' <<<"$o")" = "$mac" ] || gref "the neighbour of $ip on $br is not VM 102's $mac"; }
armlive(){ local p ps e q qs; read -r p ps e q qs < "$A/arm.pin" 2>/dev/null || return 1
  ushow "$U102" && [ "$UP" = "$p" ] && [ "$(pidstart "$p")" = "$ps" ] && [ "$(pidstart "$q")" = "$qs" ] && alive "$q"; }
gfence(){ local o
  [ ! -e "$PSTOP" ] || gref "the controller latch $PSTOP exists"
  [ "$1" = evidence ] || [ ! -e "$ISTOP" ] || gref "$ISTOP exists: no guest workload"
  cok || gref "a bound object changed"; claimok || gref "no live L126 claim"
  o=$(cat "$OWNERF" 2>/dev/null) || o="<missing>"; [ "$o" = 104 ] || gref "display-owner [$o], not 104"
  armlive || gref "the live 102 (gpu0r and QEMU) is not this arm's pin"
  gid_check; khcheck || gref "the window known_hosts is not the S0 pin"; }
keyseen(){ local f="$A/g/keyscan-$(date +%s%N).txt" r
  timeout 15 ssh-keyscan -T 10 -t ed25519 "$GIP" > "$f" 2>/dev/null; r=$?
  [ $r = 0 ] && [ "$(grep -c -E "^$GIP ssh-ed25519 " "$f")" = 1 ] || gref "host-key scan of $GIP rc=$r"
  [ "$(grep -E "^$GIP ssh-ed25519 " "$f")" = "$(cat "$KH")" ] || gref "VM 102 presents a host key other than the pinned $(cut -d' ' -f1 "$KP")"
  echo "KEY OK: VM 102 presents the pinned key $(cut -d' ' -f1 "$KP")"; }
# gssh TAG SECS CMD: payload in $A/g/TAG.payload (write-once), stderr TAG.err, the lines strictly between the markers in
# TAG.body; rc 0 only for ssh rc 0, BEGIN first, END last with the guest command's rc 0, exactly two marker lines
gssh(){ local t=$1 s=$2 c=$3 f r n e; f="$A/g/$t"; [ ! -e "$f.payload" ] || gref "write-once: $f.payload exists"
  timeout -k 5 "$s" ssh -F /dev/null -i "$GKEY" -o IdentitiesOnly=yes -o BatchMode=yes -o StrictHostKeyChecking=yes \
    -o UserKnownHostsFile="$KH" -o GlobalKnownHostsFile=/dev/null -o UpdateHostKeys=no -o HostKeyAlgorithms=ssh-ed25519 \
    -o CheckHostIP=no -o LogLevel=ERROR -o ConnectTimeout=10 "$GUSER@$GIP" "printf 'L126-BEGIN %s\n' '$t'; ( $c
); r=\$?; printf 'L126-END %s rc=%s\n' '$t' \"\$r\"" < /dev/null > "$f.payload" 2> "$f.err"; r=$?
  khcheck || gref "the window known_hosts changed during $t"
  n=$(wc -l < "$f.payload") || return 3; e=$(tail -n 1 "$f.payload")
  printf '%s gssh %s ssh_rc=%s lines=%s end=[%s]\n' "$(ts)" "$t" "$r" "$n" "$e" >> "$A/g/status.log" || return 3
  [ "$r" = 0 ] && [ "$(head -n 1 "$f.payload")" = "L126-BEGIN $t" ] && [ "$e" = "L126-END $t rc=0" ] \
    && [ "$(grep -c -E '^L126-(BEGIN|END) ' "$f.payload")" = 2 ] || { echo "gssh $t: ssh rc $r, end [$e]" >&2; return 3; }
  sed '1d;$d' "$f.payload" > "$f.body"; }
gx(){ local n=${1:-} e=${2:-} x lvl tag c prev=()
  case $n in keyseen|id|drv|irqgfx|irqmap|tools|pred|tprobe|tfinal|errlog|wsrep) lvl=evidence;; burst|sleep|wake|rt) lvl=work;;
    *) echo "gx: unknown action [$n]"; exit 2;; esac
  case $n in pred|tprobe|tfinal|errlog|wsrep) [[ $e =~ ^[0-9]{9,11}$ ]] || { echo "gx $n: epoch [$e]"; exit 2; };; esac
  case $n in burst|sleep|wake|rt) c=$e;; wsrep) c=${3:-};; *) c=1;; esac; [[ $c =~ ^[12]$ ]] || { echo "gx $n: cycle [$c]"; exit 2; }
  x=$(cat "$PD/arm-current" 2>/dev/null); case $x in A1|B1|A2|B2) A=$AD/$x;; *) gref "no current arm";; esac
  gfence "$lvl"
  case $n in
    keyseen) keyseen;;
    id) for f in "$AD"/*/guest-id.json; do [ -f "$f" ] && [ "$f" != "$A/guest-id.json" ] && prev+=(--prev "$f"); done
        gssh id 30 "$G_ID" && python3 -I "$MON" gid --body "$A/g/id.body" --build "$(pv GUEST_BUILD)" \
          --mac "$(cut -d' ' -f2 "$GID")" "${prev[@]}" --out "$A/guest-id.json" --epoch-out "$A/guest-boot-epoch";;
    drv) gssh drv 60 "$G_DRV" && python3 -I "$MON" drv --body "$A/g/drv.body" --pin "$K/guest-drv.pin" --out "$A/guest-drv.json";;
    irqgfx) gssh irqgfx 60 "$G_IRQGFX";;
    irqmap) gssh irqmap 60 "$G_IRQMAP" && python3 -I "$MON" irqs --gfx "$A/g/irqgfx.body" --map "$A/g/irqmap.body" \
              --pin "$K/guest-irqs.pin" --out "$A/guest-irqs.json";;
    tools) gssh tools 60 "$G_TOOLS" && python3 -I "$MON" tools --body "$A/g/tools.body" --pin "$K/guest-tools.pin" --out "$A/guest-tools.json";;
    pred) gssh pred 120 "${G_PRED//@EPOCH@/$e}" && python3 -I "$MON" logcount --body "$A/g/pred.body" --pat paravirt --icase \
            --min 1 --out "$A/guest-pred.json";;
    tprobe) tag="tprobe-$(date +%s%N)"; gssh "$tag" 40 "${G_TPROBE//@EPOCH@/$e}" && cat "$A/g/$tag.body";;
    tfinal) gssh tfinal 120 "${G_TFINAL//@EPOCH@/$e}" && python3 -I "$MON" logcount --body "$A/g/tfinal.body" \
              --pat 'Host command timeout' --max 0 --out "$A/c4-final.json";;
    errlog) gssh errlog 150 "${G_ERRLOG//@EPOCH@/$e}" && python3 -I "$MON" errclasses --body "$A/g/errlog.body" --out "$A/errlog-classes.json";;
    wsrep) gssh "wsrep$c" 60 "${G_WSREP//@EPOCH@/$e}" && python3 -I "$MON" wsrep --body "$A/g/wsrep$c.body" --out "$A/wake$c-wsrep.json";;
    burst) gssh "burst$c" $(( BURST_S + 30 )) "${G_BURST//@SECS@/$BURST_S}" \
             && [[ $(tail -n 1 "$A/g/burst$c.body") =~ ^BURST_DONE\ n=[1-9][0-9]*$ ]] \
             || { echo "gx burst: no successful workload terminal [$(tail -n 1 "$A/g/burst$c.body" 2>/dev/null)]" >&2; exit 3; };;
    sleep) gssh "sleep$c" 30 "$G_SLEEP";;
    wake) gssh "wake$c" 30 "$G_WAKE";;
    rt) gssh "rt$c" 10 "$G_RT";;
  esac; }

case $PH in
ctl)  shift; case " $CTL_OPS " in *" ${1:-} "*) ;; *) echo "ctl: [${1:-}] is not an op this sequence uses"; exit 2;; esac
      cok || { echo "ctl: a bound object does not hash to its pin"; exit 4; }
      exec env -u L125_ROOT -u L125_PROC -u L125_INV -u L125_TEST_REC_S L125_K="$K" L125_LANE=L126 "$CTLP" "$@";;
gx)   shift; gx "$@"; exit $?;;
final) [ "$DRY" = 1 ] && { echo "FINAL: python3 -I $MON final --ad $AD"; exit 0; }
       python3 -I "$MON" final --ad "$AD"; exit $?;;   # read-only over the four arms' records; no stand contact
s0)  # read-only; writes only under $K.  VM 102 stopped.  $K/params from the coordinator's pre-window record:
     # DROPIN62_S0 ENV102_S0 CONF102_S0 CLIENT_S0 S0_OC S0_OD GUEST_FP GUEST_HOSTKEY GUEST_BUILD
  entry work
  for k in DROPIN62_S0 ENV102_S0 CONF102_S0 CLIENT_S0 S0_OC S0_OD GUEST_FP GUEST_HOSTKEY GUEST_BUILD; do
    [ "$DRY" = 1 ] || pv $k > /dev/null || { echo "params: $k missing"; exit 2; }; done
  step 10 c "[ ! -e $PD/s0.done ] && [ ! -e $PD/claim.done ]"
  step 10 c "for t in socat flock timeout setsid sha256sum journalctl qm qemu-img python3 systemd-run ssh ssh-keyscan ssh-keygen ip ping cmp; do command -v \$t >/dev/null || { echo MISSING \$t; exit 1; }; done"
  step 10 c "sha256sum $SELF $CTLP $INVP $MON > $K/s0-bound.sha && [ \"\$(sha256sum < $CTLP | cut -c1-64)\" = $CTL_SHA ] && [ \"\$(sha256sum < $INVP | cut -c1-64)\" = $INV_SHA ] && [ \"\$(sha256sum < $MON | cut -c1-64)\" = $MON_SHA ]"
  step 10 c "[ \"\$(cat $LANED/lock.state)\" = released ] && [ ! -e $LANED/lock.owner ] && flock -n -o $FLOCKF true"
  # finding 1: the shared watcher or any unit of this lane already present is a conflict -> read-only triage (nothing stopped)
  step 20 c "o=\$(systemctl list-units --all --plain --no-legend --no-pager 'intx-watch-102*' 'l126-*') && [ -z \"\$o\" ] && [ \"\$(sha256sum < $WATCH | cut -c1-64)\" = $WATCH_SHA ]"
  step 20 c "s=\$(qm status 102) && [ \"\$s\" = 'status: stopped' ] && [ \"\$(sha256sum < $D62 | cut -c1-64)\" = $(pv DROPIN62_S0) ] && [ ! -e $D63 ] && [ ! -e $DD/64-l117-isolation.conf ] && [ ! -e $SEATCONF ]"
  step 10 c "[ \"\$(sha256sum < $ENV102 | cut -c1-64)\" = $(pv ENV102_S0) ] && [ \"\$(sha256sum < $CONF102 | cut -c1-64)\" = $(pv CONF102_S0) ]"
  # both display expansions empty: the env file has no QDEV_DISPLAY_ (grep rc exactly 1), the unit Environment neither
  step 20 c "grep -q QDEV_DISPLAY_ $ENV102; [ \$? = 1 ] && e=\$(systemctl show -p Environment $U102) && case \"\$e\" in *QDEV_DISPLAY_*) false;; esac && [ ! -e $DD/90-l125-display-env.conf ]"
  # finding 3: VM 103 positively stopped and its gpu0r positively not running
  step 20 c "s=\$(qm status 103) && [ \"\$s\" = 'status: stopped' ] && u=\$(systemctl show -p ActiveState,MainPID,Job $U103) && [ \"\$(wc -l <<<\"\$u\")\" = 3 ] && grep -q -x -E 'ActiveState=(inactive|failed)' <<<\"\$u\" && grep -q -x 'MainPID=0' <<<\"\$u\" && grep -q -x 'Job=' <<<\"\$u\" && [ ! -e $DD104/55-uniq-vgpu-panel-failover.conf ]"
  step 120 c "$C s0-units"
  step 20 c "systemctl cat $U102 $U103 qdev-host-device@104-gpu0r v-aux-seat > $K/s0.txt && cat $ENV104 >> $K/s0.txt"
  step 120 c "$C s0-pin104 $(pv S0_OC) $(pv S0_OD)"
  step 120 c "$C s0-pin102"
  # finding 4: the stock boot tuple, every input with its own status; write-once; a failed hash, a command line without
  # a disk, or a configured qm disk (efidisk0, virtio0) without its own drive-<key> volume in the command line fails
  step 600 c "python3 -I $MON tuple-pin --vmid 102 --out $K/s0-tuple.json > $K/s0-tuple.txt"
  step 10 c "python3 -I -c 'import json,sys; j=json.load(open(sys.argv[1])); print(\"serial=socket\" if j[\"serial0\"]==\"socket\" else \"serial=none\")' $K/s0-tuple.json > $K/s0-serial.txt"
  # finding 4: the guest identity (VM 102's NIC on the admitted bridge) and its host key, from the pre-window record
  step 20 c "o=\$(qm config 102) && nm=\$(sed -n 's/^net0: [a-z0-9]*=\\([0-9A-Fa-f:]*\\),bridge=\\([a-z0-9]*\\).*/\\1 \\2/p' <<<\"\$o\" | tr 'A-F' 'a-f') && read -r mac br <<<\"\$nm\" && [[ \$mac =~ ^([0-9a-f]{2}:){5}[0-9a-f]{2}\$ ]] && [ \"\$br\" = $GBR ] && (set -C; echo \"$GIP \$mac \$br\" > $GID)"
  step 20 c "[ ! -e $KH ] && [ ! -e $KP ] && [[ '$(pv GUEST_HOSTKEY)' =~ ^[A-Za-z0-9+/]+=*\$ ]] && printf '%s ssh-ed25519 %s\n' $GIP '$(pv GUEST_HOSTKEY)' > $KH.tmp && fp=\$(ssh-keygen -l -f $KH.tmp | awk '{print \$2}') && [ \"\$fp\" = '$(pv GUEST_FP)' ] && mv $KH.tmp $KH && chmod 444 $KH && (set -C; echo \"\$fp \$(sha256sum < $KH | cut -c1-64)\" > $KP)"
  step 300 c "find $FIND_ROOT -xdev \\( -path /proc -o -path /sys -o -path /tmp -o -path /var/tmp -o -path /run \\) -prune -o \\( -name '*panelctl*' -o -name 'qdev-host-select*' \\) -type f -exec sha256sum {} + > $K/client-copies.txt && awk '{print \$1}' $K/client-copies.txt | sort -u > $K/client-shas.txt"
  # every caller location that exists (none is an error: grep -r without operands would search the cwd); grep rc <= 1
  step 60 c "set --; for d in $CALLER_DIRS $CALLER_GLOB; do [ -e \"\$d\" ] && set -- \"\$@\" \"\$d\"; done; [ \$# -ge 1 ] || exit 1; grep -rl -a -e qdev-panelctl -e 'panel take' -e 'panel status' -e 'panel release' -e 'control.sock' \"\$@\" > $K/callers.txt; [ \$? -le 1 ]"
  step 120 c "$C inventory"
  step 60 c "[ ! -e $SEATCONF ] && $C seat-pin"
  step 30 c "[ \"\$(sha256sum < $PANELCTL | cut -c1-64)\" = $(pv CLIENT_S0) ] && $C pin-client $PANELCTL $(pv CLIENT_S0) pre"
  step 150 c "$C state 104"
  step 120 c "$C holders s0"
  step 300 c "$C precheck $TAR_A $SHA_A SHA256SUMS $MEM_A"
  mark s0.done "s0 recorded"
  [ "$DRY" = 1 ] || echo "S0 recorded: review $K/callers.txt, $K/s0.txt, $K/s0-tuple.json, $K/s0-bound.sha before s1";;
s1)  # claim + its deadline at once (finding 1), companion record, run dir, both packages staged (archive-verified)
  entry work
  step 10 c "[ -e $PD/s0.done ] && [ ! -e $PD/claim.done ]"
  step 120 m "T0=\$(date +%s) && $C lock-take 'VM 102 L126 B-double-prime INTx control (A/B/A/B SMOKE-28 vs main 3188f8e)' && (set -C; echo \$(( T0 + $WINDOW_S )) > $DL) && (set -C; echo \"claim \$(cat $K/lock.claim) at \$T0 deadline \$(cat $DL)\" > $PD/claim.done)"
  BUDGET=reserve
  step 10 c "printf '%s L126: take; VM 102 claimed by the L126 stand controller (lock.state=held, lock.owner L126 %s); window %s s to %s\n' \"\$(date -u +%FT%TZ)\" \"\$(cat $K/lock.claim)\" $WINDOW_S \"\$(date -u -d @\$(cat $DL) +%FT%TZ)\" >> $UST"
  step 60 m "$C run-new"
  step 120 c "[ \"\$(sha256sum < $TAR_B | cut -c1-64)\" = $SHA_B ] && [ \"\$(sha256sum < $TAR_A | cut -c1-64)\" = $SHA_A ]"
  step 300 c "$C precheck $TAR_B $SHA_B SHA256SUMS $MEM_B"
  step 900 m "$C stage $TAR_A $SHA_A SHA256SUMS $MEM_A"      # an existing $P_A is reused only if stage_verify proves it is the tar
  step 900 m "$C stage $TAR_B $SHA_B SHA256SUMS $MEM_B"
  mark s1.done "s1 claimed and staged";;
cutover)  # seat hold, drain, both 63 files preserved, units, client, KNOWN (L117 seq cutover order)
  entry work; BUDGET=reserve
  step 10 c "[ -e $PD/s1.done ] && [ ! -e $PD/cutover.done ]"
  step 120 m "$C seat-hold"
  step 120 m "$C drain"
  step 60 c "$C mk-gpu0r-dropin $P_A && R=\$(cat $K/current-run) && cp \$R/63-l125-vm102-displays.conf $K/63-A.conf && cp \$R/dropin.diff $K/63-A.diff"
  step 60 c "$C mk-gpu0r-dropin $P_B && R=\$(cat $K/current-run) && cp \$R/63-l125-vm102-displays.conf $K/63-B.conf && cp \$R/dropin.diff $K/63-B.diff"
  step 10 c "for x in A B; do [ \"\$(grep -c '^[<>]' $K/63-\$x.diff)\" = 2 ] || exit 1; done && grep -q -F '$P_A/qdev/qdev-host ' $K/63-A.conf && grep -q -F '$P_B/qdev/qdev-host ' $K/63-B.conf && sha256sum $K/63-A.conf $K/63-B.conf $K/63-A.diff $K/63-B.diff > $K/63-files.sha"
  step 10 c "[ \"\$(sha256sum < $D62 | cut -c1-64)\" = $(pv DROPIN62_S0) ] && cp $D62 $K/62-s0.conf"   # the argv oracle
  step 120 m "$C mf-put units $K/63-A.conf $D63 644"
  step 120 m "$C mf-rm units $D62"
  step 120 m "$C mf-put client $P_A/qdev/qdev-panelctl $PANELCTL 755 replace"
  step 30 m "$C pin-client $PANELCTL $CLIENT28"
  step 60 m "$C daemon-reload"
  step 150 c "$C state 104"
  step 10 c "systemctl cat $U102 > $K/cutover-unit.txt"
  mark cutover.done "63 = A installed, 62 removed, client $CLIENT28 pinned";;
arm)  # one arm: restart, bind (finding 4), watcher + readiness, the arm monitor (finding 2), workload, collection
  case $ARG in A1|A2) PK=A; PX=$P_A; QX=$QDEV_A;; B1|B2) PK=B; PX=$P_B; QX=$QDEV_B;; *) echo "arm A1|B1|A2|B2"; exit 2;; esac
  case $ARG in B1) MATCH="--match-dir $AD/A1";; B2) MATCH="--match-dir $AD/A2 --match-dir $AD/A1";; *) MATCH="";; esac
  entry work; BUDGET=reserve; A=$AD/$ARG
  NEXT=none; for x in A1 B1 A2 B2; do [ -e "$PD/arm-$x.done" ] || { NEXT=$x; break; }; done
  step 10 c "[ -e $PD/cutover.done ] && [ $NEXT = $ARG ] && [ ! -e $PD/arm-$ARG.slot ] && [ \$(( \$(cat $DL) - \$(date +%s) - $EXIT_RESERVE_S )) -ge $ARM_NEED_S ] && mkdir $A $A/g"
  [ "$ARG" = A1 ] || step 300 m "$C mf-put units $K/63-$PK.conf $D63 644 replace && $C daemon-reload"
  step 20 c "[ \"\$(sha256sum < $D63 | cut -c1-64)\" = \"\$(sha256sum < $K/63-$PK.conf | cut -c1-64)\" ] && [ ! -e $D62 ] && n=\$(systemctl show -p NeedDaemonReload --value $U102) && [ \"\$n\" = no ]"
  step 150 c "$C state 104"
  step 20 c "s=\$(qm status 103) && [ \"\$s\" = 'status: stopped' ] && u=\$(systemctl show -p ActiveState,MainPID,Job $U103) && [ \"\$(wc -l <<<\"\$u\")\" = 3 ] && grep -q -x -E 'ActiveState=(inactive|failed)' <<<\"\$u\" && grep -q -x 'MainPID=0' <<<\"\$u\" && grep -q -x 'Job=' <<<\"\$u\""
  # this arm's own unit names must not exist yet (a never-loaded transient unit shows inactive with no invocation)
  step 20 c "for u in l126-iw-102-$ARG l126-ser-102-$ARG; do o=\$(systemctl show -p ActiveState,InvocationID \$u) && [ \"\$(wc -l <<<\"\$o\")\" = 2 ] && grep -q -x 'ActiveState=inactive' <<<\"\$o\" && grep -q -x 'InvocationID=' <<<\"\$o\" || exit 1; done && [ \"\$(cat $K/panelctl.pin)\" = '$PANELCTL $CLIENT28 new' ] && (set -C; date +%s > $PD/arm-$ARG.slot) && echo $ARG > $PD/arm-current.tmp && mv $PD/arm-current.tmp $PD/arm-current"
  if [ "$DRY" = 1 ]; then RS='<min(900, avail-60), >= '$RESTART_MIN_S'>'; RSC=960; else RS=$(( $(avail) - 60 )); [ "$RS" -le 900 ] || RS=900
    [ "$RS" -ge "$RESTART_MIN_S" ] || triage "the restart needs ${RESTART_MIN_S} s inside the budget; $RS s remain"; RSC=$(( RS + 60 )); fi
  step "$RSC" m "RESTART_S=$RS $C restart $QX"
  # bind the live qdev-host and QEMU processes and the loaded package to this arm (finding 4: exact identities)
  if [ "$DRY" = 1 ]; then echo "BIND: arm.pin = gpu0r MainPID + start time (exe sha $QX, readlink $PX/qdev/qdev-host, plugin and libmlapi mapped from $PX) + QEMU pid (qm status --verbose) + start time"; PID='<PID>'; QPID='<QPID>'
  else
    ushow "$U102" && [ "$UA" = active ] && [ "$UP" -gt 1 ] || triage "102-gpu0r is not active with a MainPID after the restart"
    PID=$UP; PSTART=$(pidstart "$PID") && [ -n "$PSTART" ] || triage "no start time for $PID"
    [ "$(sha "/proc/$PID/exe")" = "$QX" ] && [ "$(readlink "/proc/$PID/exe")" = "$PX/qdev/qdev-host" ] || triage "pid $PID is not this arm's qdev-host"
    grep -q -F "$PX/qdev/plugins/uniq-vgpu.so" "/proc/$PID/maps" && grep -q -F "$PX/lib/libmlapi.so" "/proc/$PID/maps" || triage "pid $PID does not map this arm's plugin and libmlapi"
    o=$(timeout 10 qm status 102 --verbose) || triage "qm status 102 --verbose failed"
    QPID=$(sed -n 's/^pid: //p' <<<"$o"); [[ $QPID =~ ^[0-9]+$ ]] && QSTART=$(pidstart "$QPID") && [ -n "$QSTART" ] || triage "no running QEMU for VM 102 ($QPID)"
    (set -C; echo "$PID $PSTART $(date +%s) $QPID $QSTART" > "$A/arm.pin") || triage "arm.pin write"; slog "bound: gpu0r $PID/$PSTART QEMU $QPID/$QSTART"
  fi
  step 30 c "python3 -I $MON argv --dropin $K/62-s0.conf --pkg $PX --pid $PID > $A/argv.txt"
  step 300 c "python3 -I $MON tuple-check --pin $K/s0-tuple.json --qpid $QPID --out $A/tuple.json > $A/tuple.txt"
  # the owned, per-arm watcher and (S0 serial socket only) serial capture; each launch's invocation recorded (finding 1)
  step 30 c "systemd-run --unit=l126-iw-102-$ARG --collect --quiet -p Nice=10 -p CPUQuota=10% -p RuntimeMaxSec=3000 $WATCH --vmid 102 --out $A/intx-watch --marker $A/INTX-WATCH.marker"
  ownrec watch "l126-iw-102-$ARG"
  if [ "$DRY" = 1 ] || [ "$(cat "$K/s0-serial.txt" 2>/dev/null)" = serial=socket ]; then
    step 30 c "grep -q -x serial=socket $K/s0-serial.txt && systemd-run --unit=l126-ser-102-$ARG --collect --quiet -p RuntimeMaxSec=3000 socat -u UNIX-CONNECT:$QSERIAL OPEN:$A/serial.log,creat,append"
    ownrec serial "l126-ser-102-$ARG"
  fi
  # readiness (finding 2): one start record with this QEMU PID, this qdev-host PID and the INTID, then an E=1 heartbeat
  step "$(( READY_S + 10 ))" c "python3 -I $MON ready --watchlog $A/intx-watch/watch.log --qpid $QPID --pid $PID --timeout $READY_S --out $A/ready.json"
  if [ "$DRY" = 1 ]; then echo "MONITOR START: $MON arm --armdir $A --arm $ARG --pid <PID> --pstart <PSTART> --qpid <QPID> --seq $SELF --watchunit/--watchinv (own-watch) [--serialunit/--serialinv] --ctl $C102 --panelstop $PSTOP --seqstop $ISTOP $MATCH $MON_X; wait for mon.ready (first poll)"
  else
    read -r wu wi _ < "$A/own-watch" || triage "no watcher ownership record"; SER=()
    [ -f "$A/own-serial" ] && { read -r su si _ < "$A/own-serial" || triage "own-serial unreadable"; SER=(--serialunit "$su" --serialinv "$si"); }
    cok || triage "a bound object changed (before the monitor start)"
    python3 -I "$MON" arm --armdir "$A" --arm "$ARG" --pid "$PID" --pstart "$PSTART" --qpid "$QPID" --seq "$SELF" \
      --watchunit "$wu" --watchinv "$wi" "${SER[@]}" --ctl "$C102" --panelstop "$PSTOP" --seqstop "$ISTOP" $MATCH $MON_X \
      > "$A/mon.out" 2>&1 < /dev/null &
    MPID=$!; MSTART=$(pidstart "$MPID") || true; [ -n "$MSTART" ] || triage "the arm monitor did not start"
    echo "$MPID $MSTART" > "$A/mon.pid"; MONF=$A/MON.STOP
    for _ in $(seq 60); do [ -e "$A/mon.ready" ] && break; monchk "monitor start"; sleep 0.5; done
    [ -e "$A/mon.ready" ] || triage "the arm monitor did not complete its first poll within 30 s"; slog "monitor $MPID live"
  fi
  # C1 for this process: its route line in its own journal since the restart slot
  if [ "$DRY" = 1 ]; then echo "JCOLLECT boot: the bound PID's journal since the restart slot, arm identity header"
  else monchk "jcollect boot"; budgetchk; jcollect "$A" boot || triage "the bound PID's journal could not be collected"; fi
  step 10 c "n=\$(grep -c -F 'irq: the client now triggers intx' $A/journal-pid$PID-boot.txt) && [ \"\$n\" -ge 1 ] && echo \$n > $A/c1-route.n"
  waitc "$SETTLE_S"
  # finding 4: the actual guest session, before any workload: the presented key, identity, stock driver, IRQ nubs, tools
  step 30 c "$SELF gx keyseen"
  step 60 c "$SELF gx id"
  step 90 c "$SELF gx drv"
  step 90 c "$SELF gx irqgfx"
  step 90 c "$SELF gx irqmap"
  step 90 c "$SELF gx tools"
  step 150 c "$SELF gx pred \$(cat $A/guest-boot-epoch)"     # the positive control: producer rc 0, header, >= 1 kernel Paravirt line
  for c in 1 2; do
    pmark begin "burst$c"; [ "$DRY" = 1 ] || T0B=$(date +%s)
    step $(( BURST_S + 40 )) c "$SELF gx burst $c"           # its successful terminal (BURST_DONE n>=1, rc 0) is required
    [ "$DRY" = 1 ] && waitc "max(0, $PH_BURST - elapsed)" || { r=$(( PH_BURST - ($(date +%s) - T0B) )); [ $r -le 0 ] || waitc $r; }
    pmark end "burst$c"
    phase "idle$c" "$PH_IDLE"
    # finding 6: positive sleep evidence: a fresh valid capture, else the bound endpoint's parsed "ok <seq> off"
    step 200 c "t=\$(date +%s) && $C shot $ARG-pre-sleep$c && python3 -I $MON pngok --file $K/run-$ARG-pre-sleep$c-half.png --since \$t"
    step 40 c "$SELF gx sleep $c"
    waitc "$SLEEP_WAIT_S"
    step 230 c "t=\$(date +%s); if $C shot $ARG-sleep$c && python3 -I $MON pngok --file $K/run-$ARG-sleep$c-half.png --since \$t; then echo shot > $A/sleep$c.kind; else python3 -I $MON frame --pid $PID --ctl $C102 --expect off --out $A/sleep$c-frame.json && echo off > $A/sleep$c.kind; fi"
    phase "sleep$c" "$PH_SLEEP"
    step 40 c "$SELF gx wake $c"
    step 20 c "s=\$(date +%s%N) && $SELF gx rt $c && echo \"rt_ms=\$(( (\$(date +%s%N) - s) / 1000000 ))\" > $A/wake$c-rt.txt"
    waitc "$WAKE_WAIT_S"
    # the wake capture: fresh and valid; after a sleep capture cmp must be exactly 1 (different); after "off" the
    # endpoint must show an enabled scanout again
    step 230 c "t=\$(date +%s) && $C shot $ARG-wake$c && python3 -I $MON pngok --file $K/run-$ARG-wake$c-half.png --since \$t && k=\$(cat $A/sleep$c.kind) && case \$k in shot) cmp -s $K/run-$ARG-sleep$c-half.png $K/run-$ARG-wake$c-half.png; [ \$? = 1 ];; off) python3 -I $MON frame --pid $PID --ctl $C102 --expect on --out $A/wake$c-frame.json;; *) false;; esac"
    step 90 c "$SELF gx wsrep \$(cat $A/guest-boot-epoch) $c && echo ok > $A/wake$c.ok"
    phase "postwake$c" "$PH_POST"
  done
  # collection, with the monitor still live (finding 2); C4 over the whole boot (finding 5)
  step 150 c "$SELF gx tfinal \$(cat $A/guest-boot-epoch)"
  step 180 c "$SELF gx errlog \$(cat $A/guest-boot-epoch)"
  if [ "$DRY" = 1 ]; then echo "JCOLLECT end: the bound PID's journal since the restart slot, arm identity header"
  else monchk "jcollect end"; budgetchk; jcollect "$A" end || triage "the bound PID's journal could not be collected"; fi
  if [ "$DRY" = 1 ]; then echo "MONITOR END: touch $A/MON.END; wait <= 20 s; rc 0 and no MON.STOP required"
  else : > "$A/MON.END"; for _ in $(seq 40); do malive || break; sleep 0.5; done
    malive && triage "the arm monitor did not end within 20 s of MON.END"
    wait "$MPID"; r=$?; MPID=""; MONF=""
    [ -s "$A/MON.STOP" ] && triage "monitor STOP: $(head -1 "$A/MON.STOP")"; [ $r = 0 ] || triage "the arm monitor ended with rc $r"
  fi
  step 60 c "python3 -I $MON score --armdir $A --arm $ARG $MATCH --seqstop $ISTOP > $A/score.txt"
  [ "$DRY" = 1 ] && ownstop || { ownstop "$A"/own-* || triage "an owned invocation of this arm did not stop"; }
  step 10 c "[ ! -e $A/INTX-WATCH.marker ] && [ ! -e $A/intx-watch/trigger.txt ] && [ ! -e $A/intx-watch/TRIGGERED ]"
  step 150 c "$C state 104"
  mark "arm-$ARG.done" "arm $ARG collected";;
exit)  # the clear-controller exit (finding 1): after a full run, a partial s1/cutover or an L126.STOP; PANEL.STOP refuses
  entry exit; BUDGET=window
  if [ "$DRY" = 1 ]; then echo "EXIT CHECKS: claim.done present, exit.done absent, the L126 claim live, bound objects intact, an L126.STOP only recorded"
  else
    [ -e "$PD/claim.done" ] || { echo "REFUSE exit: no claim was taken (nothing to release)"; exit 3; }
    [ ! -e "$PD/exit.done" ] || { echo "REFUSE exit: done already"; exit 3; }
    claimok || { echo "REFUSE exit: the L126 claim is not live (lock.state/lock.owner)"; exit 3; }
    cok || { facts; echo "REFUSE exit: a bound object changed: the coordinator decides"; exit 3; }
    [ -e "$ISTOP" ] && slog "exit after $ISTOP: $(head -1 "$ISTOP")"
  fi
  [ "$DRY" = 1 ] && ownstop || { ownstop "$AD"/*/own-* || triage "exit: an owned invocation did not stop"; }
  step 20 c "$C stop-show"
  step 150 c "$C state 104"
  # 102: a guarded stop only if this run ever restarted it; untouched, the stopped terminal is verified directly
  if [ "$DRY" = 1 ] || compgen -G "$PD/arm-*.slot" > /dev/null; then
    if [ "$DRY" = 1 ]; then RS='<min('$EXIT_RESTART_S', left-300), >= 480>'; RSC=$(( EXIT_RESTART_S + 60 )); else RS=$(( $(left) - 300 )); [ "$RS" -le "$EXIT_RESTART_S" ] || RS=$EXIT_RESTART_S
      [ "$RS" -ge 480 ] || triage "exit: the guarded stop needs 480 s; $RS remain"; RSC=$(( RS + 60 )); fi
    step "$RSC" m "RESTART_S=$RS $C restart stopped"
  fi
  step 30 c "s=\$(qm status 102) && [ \"\$s\" = 'status: stopped' ] && u=\$(systemctl show -p ActiveState,MainPID,Job $U102) && grep -q -x -E 'ActiveState=(inactive|failed)' <<<\"\$u\" && grep -q -x 'MainPID=0' <<<\"\$u\" && grep -q -x 'Job=' <<<\"\$u\""
  # an absence needs a proven capture: the helper's BOOT and END rc=0 lines, then neither a QDEV control= nor a SOCK path=
  step 120 c "$C inventory > $K/exit-inventory.txt && grep -q '^BOOT ' $K/exit-inventory.txt && grep -q -x 'END rc=0' $K/exit-inventory.txt && { grep -q -E '(control=|SOCK path=)$C102( |\$)' $K/exit-inventory.txt; [ \$? = 1 ]; }"
  # only the manifest groups this run applied (the controller's own record), newest first inside each group
  if [ "$DRY" = 1 ] || [ -s "$K/current-run" ]; then
    step 30 c "$C mf-show > $K/exit-mf.txt"
    for g in units client seat; do
      if [ "$DRY" = 1 ]; then echo "IF open $g entries in $K/exit-mf.txt:"; else
        o=$(sed -n "s/^open $g: //p" "$K/exit-mf.txt"); [ "$(grep -c "^open $g: " "$K/exit-mf.txt")" = 1 ] || triage "mf-show has no single 'open $g' line"
        [ -n "${o// /}" ] || { slog "exit: group $g has no open entries"; continue; }; fi
      step 300 m "$C mf-rollback $g"
      [ "$g" = units ] && step 60 m "$C daemon-reload"
    done
  fi
  if [ "$DRY" = 1 ] || [ "$(cat "$K/panelctl.pin" 2>/dev/null)" != "$PANELCTL $(pv CLIENT_S0) pre" ]; then
    step 30 m "$C pin-client $PANELCTL $(pv CLIENT_S0) pre"; fi
  step 150 c "$C state 104"
  step 20 c "[ \"\$(sha256sum < $D62 | cut -c1-64)\" = $(pv DROPIN62_S0) ] && [ ! -e $D63 ] && s=\$(qm status 102) && [ \"\$s\" = 'status: stopped' ] && [ ! -e $SEATCONF ] && [ \"\$(sha256sum < $PANELCTL | cut -c1-64)\" = $(pv CLIENT_S0) ] && [ \"\$(sha256sum < $CONF102 | cut -c1-64)\" = $(pv CONF102_S0) ]"
  step 60 m "$C lock-release 'L126 VM 102 INTx control done; VM 102 stopped, 62 restored, seat and client restored.'"
  step 10 c "printf '%s L126: done; VM 102 stopped, handed-over state verified, claim released (flock free).\n' \"\$(date -u +%FT%TZ)\" >> $UST"
  mark exit.done "exit: handed over";;
*) echo "usage: l126-seq.sh s0|s1|cutover|arm A1|B1|A2|B2|exit|final | ctl OP... | gx NAME [ARG...]"; exit 2;;
esac
