#!/bin/bash
# L126 R3 offline harness: a DOUBLE of the l125-stand.sh controller (AppleVirgl main 36e3bb49fa, sha 086b140a; R11: plus
# the S102 R3 op `halted` of AppleVirgl main 0278973b9e, sha e13fa4c1, in its observable outcome).  It keeps
# the controller's interface and output shapes for the ops l126-seq.sh uses (read from that file): every message is
# "<ts> <OP>: msg" on stdout and in $K/l125.log; refusals exit 3, STOPs exit 4; `state` latches PANEL.STOP ("104: no
# pin") when $K/104.pin is absent (chk104); `inventory` prints the helper lines ending "END rc=0", then its log line;
# `mf-show` prints the manifest (SEQ<TAB>G<TAB>KIND<TAB>D<TAB>PR<TAB>AF), "done: ..." and "open <g>: ..." lines; mf-put
# refuses a pre-existing path without `replace`; mf-rollback restores a group newest first and refuses on PANEL.STOP;
# `mf-rollback seat` needs the client group closed; `restart` needs the seat hold and takes RESTART_S; `shot` exits 3
# without a capture.  State: files under $L125_K and $DBL_ST.  This is NOT controller, host, systemd or GPU evidence.
set -u
OP=${1:-}; shift || true
K=${L125_K:?}; LANE=${L125_LANE:-L125}; S=${DBL_ST:?}; L=${DBL_LANED:?}
LATCH=$K/PANEL.STOP; RUN=$(cat "$K/current-run" 2>/dev/null) || RUN=""; MF=${RUN:+$RUN/manifest}; MFD=${RUN:+$RUN/manifest.done}
ts(){ date -u +%FT%T.%3NZ; }
log(){ local m; m="$(ts) $OP: $*"; printf '%s\n' "$m"; printf '%s\n' "$m" >> "$K/l125.log"; }
die(){ local rc=$1; shift; log "$*"; exit "$rc"; }
sha(){ local s; s=$(sha256sum < "$1" 2>/dev/null) || return 1; printf '%s' "${s:0:64}"; }
latch(){ if [ -e "$LATCH" ]; then printf '%s %s\n' "$(ts)" "$*" >> "$LATCH"; else printf '%s %s\n' "$(ts)" "$*" > "$LATCH"; fi; }
pstart(){ sed 's/.*) //' "/proc/$1/stat" 2>/dev/null | awk '{print $20}'; }
palive(){ [ -n "$1" ] && [ "$1" != 0 ] && [ -d "/proc/$1" ] && [ "$(sed 's/.*) //' "/proc/$1/stat" 2>/dev/null | awk '{print $1}')" != Z ]; }
printf '%s %s %s\n' "$(date +%s.%N)" "$OP" "$*" >> "$S/ctl-calls.log"
# the arm monitor's liveness at this call (recorded only between its start and MON.END)
a=$(cat "$K/phase/arm-current" 2>/dev/null) && [ -f "$K/arms/$a/mon.pid" ] && [ ! -e "$K/arms/$a/MON.END" ] && {
  read -r mp ms < "$K/arms/$a/mon.pid"; if palive "$mp" && [ "$(pstart "$mp")" = "$ms" ]; then lv=alive; else lv=dead; fi
  printf '%s ctl %s %s mon=%s\n' "$(date +%s.%N)" "$OP" "${1:-}" "$lv" >> "$S/monlive.log"; }
if [ -e "$S/fail.$OP" ]; then m=$(cat "$S/fail.$OP.match" 2>/dev/null || echo '*')
  # shellcheck disable=SC2053
  [[ "$*" == $m ]] && die "$(cat "$S/fail.$OP")" "STOP $OP: injected failure (double)"; fi
[ -e "$S/delay.$OP" ] && sleep "$(cat "$S/delay.$OP")"
# R6: $DBL_ST/hook.ctl (a scenario's own snippet, sourced with OP and the args) runs before the op (deadline edges)
[ -e "$S/hook.ctl" ] && . "$S/hook.ctl"
needrun(){ [ -n "$RUN" ] && [ -f "$MF" ] || die 3 "REFUSE $OP: no current run"; }
nolatch(){ [ ! -e "$LATCH" ] || die 4 "REFUSE: $LATCH exists ($(head -1 "$LATCH")); resolve the state read-only and use stop-clear"; }
mfseq(){ local n; n=$(wc -l < "$MF"); echo $(( n + 1 )); }
mf_open(){ local G=$1; awk -F'\t' -v g="$G" '$2==g{print $1}' "$MF" | while read -r s; do grep -q -x "$s" "$MFD" 2>/dev/null || echo "$s"; done; }
objstate(){ if [ -L "$1" ]; then echo "link:$(readlink "$1")"; elif [ -f "$1" ]; then echo "file:$(sha "$1")"; elif [ -d "$1" ]; then echo dir; else echo absent; fi; }
u102pid(){ local i p f="$S/units/qdev-host-device@102-gpu0r"; [ -f "$f" ] && read -r i p < "$f" || { echo 0; return; }; palive "$p" && echo "$p" || echo 0; }
qpid(){ local p; p=$(cat "$S/qemu.pid" 2>/dev/null) || return 1; palive "$p" && echo "$p"; }
stop102(){ local p q; p=$(u102pid); q=$(qpid)
  for x in $p $q; do [ "$x" != 0 ] && kill -TERM -- "-$x" 2>/dev/null; done
  for _ in 1 2 3 4 5 6 7 8 9 10; do { [ "$p" = 0 ] || ! palive "$p"; } && { [ -z "$q" ] || ! palive "$q"; } && break; sleep 0.2; done
  printf '%s 0\n' "$(cat "$S/units/qdev-host-device@102-gpu0r.inv" 2>/dev/null)" > "$S/units/qdev-host-device@102-gpu0r"; rm -f "$S/qemu.pid"; }
case $OP in
stop-show) [ -e "$LATCH" ] && { cat "$LATCH"; exit 4; }; log "no latch"; exit 0;;
state) EXP=${1:?EXP}
  [ -e "$K/104.pin" ] || { latch "104: no pin"; die 5 "STOP 104: no pin ($K/104.pin)"; }
  o=$(cat "$DBL_OWNERF" 2>/dev/null) || o="<missing>"
  [ "$o" = "$EXP" ] || { log "state $EXP: NOT KNOWN (no status sent): record [$o]; "; exit 4; }
  log "state $EXP: KNOWN";;
inventory) F="$K/inventory-$(date -u +%H%M%S.%N).txt"
  { echo "BOOT 00000000-0000-4000-8000-00000000l126"
    echo "QDEV pid=4104 start=104 sha=$(printf 104 | sha256sum | cut -c1-64) parse=ok kms=card1 standby=0 control=/run/qdev-host/104-gpu0r/control.sock "
    p=$(u102pid); [ "$p" != 0 ] && echo "QDEV pid=$p start=$(pstart "$p") sha=$(sha "/proc/$p/exe") parse=ok kms=card1 standby=1 control=$DBL_C102 "
    echo "SOCK path=/run/qdev-host/104-gpu0r/control.sock pids=4104"
    [ "$p" != 0 ] && echo "SOCK path=$DBL_C102 pids=$p"
    echo "END rc=0"; } > "$F"
  cat "$F"; log "inventory -> $F rc=0";;
holders) T=${1:?tag}; F="$K/holders-$T.txt"; [ -e "$F" ] && die 3 "REFUSE holders: $F exists"; echo "END rc=0" > "$F"; log "holders $T: card2 baseline []";;
s0-units) [ -e "$K/units-s0.txt" ] && die 3 "REFUSE: units-s0.txt exists"; echo units > "$K/units-s0.txt"; log "s0-units: recorded $(sha "$K/units-s0.txt" | cut -c1-16)";;
s0-pin104) [ -e "$K/104.pin" ] && die 3 "REFUSE s0-pin104: a pin exists"; echo "1 4104 104 $(printf 104 | sha256sum | cut -c1-64)" > "$K/104.pin"
  log "s0-pin104: 104 pinned (owner check ${1:-} ${2:-})";;
s0-pin102) echo absent > "$K/102.stage"; echo restart > "$K/restart102.sha"; log "s0-pin102: VM 102 stopped: stage absent";;
seat-pin) [ -e "$K/seat.pin" ] && die 3 "REFUSE seat-pin: a pin exists"; echo "seat 1 2 bash $DBL_SEATCONF" > "$K/seat.pin"; log "seat-pin: [seat]";;
pin-client) PP=${1:?path}; PS=${2:?sha}; M=new; [ "${3:-}" = pre ] && M=pre
  [ "$(sha "$PP")" = "$PS" ] || die 4 "STOP pin-client: $PP is $(sha "$PP"), not $PS"
  w1=$(grep -a -c 'waiting: ' "$PP"); w2=$(grep -a -c 'cannot be probed' "$PP")
  [ $M = pre ] || { [ "$w1" -gt 0 ] && [ "$w2" -gt 0 ]; } || die 4 "STOP pin-client: witnesses waiting=$w1 cannot-be-probed=$w2"
  echo "$PP $PS $M" > "$K/panelctl.pin"; log "pin-client: $PP $PS ($M; waiting=$w1 cannot-be-probed=$w2)";;
precheck) [ "$(sha "${1:?tar}")" = "${2:?sha}" ] || die 4 "STOP precheck: $1 is not $2"; log "precheck: $1 verified (read-only)";;
lock-take) S0=$(cat "$L/lock.state" 2>/dev/null); [ "$S0" = released ] || die 3 "REFUSE lock.state='$S0' (not released)"
  C="$(date -u +%Y%m%dT%H%M%SZ)-$$"; echo "$C" > "$K/lock.claim"; echo "$LANE $C" > "$L/lock.owner"; echo held > "$L/lock.state"
  # R4: the controller writes and reads back the claim, then appends STAND-STATE.txt; a failed append exits 4 with the
  # claim live ($DBL_ST/fail.lock-take-append injects that failure)
  [ -e "$S/fail.lock-take-append" ] && die 4 "STOP lock-take: STAND-STATE.txt write failed"
  printf '%s %s: %s; claim %s\n' "$(date -u +%FT%TZ)" "$LANE" "${1:-}" "$C" >> "$L/STAND-STATE.txt"; log "lock-take: claim $C, lock.state=held";;
lock-release) [ -e "$LATCH" ] && die 4 "REFUSE lock-release: $LATCH exists; the stand stays claimed until the state is resolved"
  [ "$(cat "$L/lock.owner" 2>/dev/null)" = "$LANE $(cat "$K/lock.claim" 2>/dev/null)" ] || die 4 "STOP lock-release: the claim is not this lane's"
  echo released > "$L/lock.state"; rm -f "$L/lock.owner" "$K/lock.claim"
  # R5: like the controller (l125-stand.sh line 571) lock.state=released is published BEFORE the handoff append;
  # $DBL_ST/fail.lock-release-append makes that append fail after the release took effect
  [ -e "$S/fail.lock-release-append" ] && die 4 "STOP lock-release: STAND-STATE.txt write failed"
  printf '%s %s: %s Claim released (flock free).\n' "$(date -u +%FT%TZ)" "$LANE" "${1:-}" >> "$L/STAND-STATE.txt"; log "lock-release: flock free; lock.state=released";;
run-new) nolatch
  if [ -n "$RUN" ] && [ -f "$MF" ]; then O=$(for g in units conn client seat; do mf_open $g; done | paste -sd' '); [ -z "$O" ] || die 3 "REFUSE run-new: open [$O]"; fi
  N="$K/runs/$(date -u +%Y%m%dT%H%M%SZ)-$$"; mkdir -p "$K/runs" && mkdir "$N" && : > "$N/manifest" && echo "$N" > "$K/current-run" || die 4 "STOP run-new"
  log "run-new: $N";;
stage) [ "$(sha "${1:?tar}")" = "${2:?sha}" ] || die 4 "STOP stage: $1"; log "stage: $1 verified; the package dir exists (double)";;
seat-hold) needrun; [ -e "$K/seat.held" ] && die 3 "REFUSE seat-hold: already held"
  echo "SWITCH_CMD=true" > "$RUN/seat.conf"; SEQ=$(mfseq); printf '%s\tseat\tput\t%s\tabsent\tfile:%s:644\n' "$SEQ" "$DBL_SEATCONF" "$(sha "$RUN/seat.conf")" >> "$MF"
  cp "$RUN/seat.conf" "$DBL_SEATCONF"; echo held > "$K/seat.held"; log "seat-hold: SWITCH_CMD is now the no-op";;
drain) log "drain: no client in flight";;
daemon-reload) # R4: like the controller: reload, then the 102 unit's NeedDaemonReload must read no
  systemctl daemon-reload || die 4 "STOP daemon-reload rc=$?"
  N=$(systemctl show -p NeedDaemonReload --value qdev-host-device@102-gpu0r) || die 4 "STOP daemon-reload: show"
  [ "$N" = no ] || die 4 "STOP daemon-reload: NeedDaemonReload=$N"; log "daemon-reload: ok";;
mk-gpu0r-dropin) P=${1:?pkgdir}; needrun; SRC="$DBL_DD/62-l125-vm102-smoke22.conf"; O="$RUN/63-l125-vm102-displays.conf"
  [ -f "$SRC" ] || die 3 "REFUSE mk-gpu0r-dropin: no 62"
  old=$(grep -o -E '/opt/uniq-vgpu/main-package-[^/ ]*SMOKE-22' "$SRC" | sort -u); [ "$(wc -l <<<"$old")" = 1 ] || die 3 "REFUSE mk-gpu0r-dropin: SMOKE-22 dir not unique"
  awk -v o="$old" -v n="$P" '/^ExecStart=./{gsub(o, n)} {print}' "$SRC" > "$O"
  diff "$SRC" "$O" > "$RUN/dropin.diff"; [ $? = 1 ] || die 3 "REFUSE mk-gpu0r-dropin: diff failed or nothing changed"
  log "mk-gpu0r-dropin: $O; diff in $RUN/dropin.diff ($(grep -c '^[<>]' "$RUN/dropin.diff") lines)";;
mf-put) G=${1:?group}; SRC=${2:?src}; D=${3:?dest}; MODE=${4:?mode}; REP=${5:-}; needrun
  PR=$(objstate "$D"); case $PR in absent) ;; file:*|link:*) [ "$REP" = replace ] || die 3 "REFUSE mf-put: $D exists ($PR); a pre-existing path is not admitted";; esac
  SEQ=$(mfseq); [ "${PR%%:*}" = file ] && cp -p "$D" "$RUN/bk.$SEQ"
  printf '%s\t%s\tput\t%s\t%s\tfile:%s:%s\n' "$SEQ" "$G" "$D" "$PR" "$(sha "$SRC")" "$MODE" >> "$MF"
  cp "$SRC" "$D" && chmod "$MODE" "$D" || die 4 "STOP mf-put: $D"; log "mf-put $SEQ [$G] $D ($PR -> file)";;
mf-rm) G=${1:?group}; D=${2:?dest}; needrun; PR=$(objstate "$D"); case $PR in file:*) ;; *) die 3 "REFUSE mf-rm: $D is $PR";; esac
  SEQ=$(mfseq); cp -p "$D" "$RUN/bk.$SEQ"; printf '%s\t%s\trm\t%s\t%s\tabsent\n' "$SEQ" "$G" "$D" "$PR" >> "$MF"; rm -f "$D"; log "mf-rm $SEQ [$G] $D ($PR)";;
mf-show) needrun; cat "$MF"; echo "done: $(paste -sd' ' "$MFD" 2>/dev/null)"; for g in units conn client seat; do echo "open $g: $(mf_open $g | paste -sd' ')"; done;;
mf-rollback) G=${1:?group}; nolatch; needrun
  [ "$G" = seat ] && [ -n "$(mf_open client)" ] && die 4 "STOP mf-rollback seat: the client group is not restored yet"
  n=0
  while IFS=$'\t' read -r SEQ g KIND D PR AF; do [ "$g" = "$G" ] || continue; grep -q -x "$SEQ" "$MFD" 2>/dev/null && continue
    case $PR in absent) rm -f "$D";; file:*) cp -p "$RUN/bk.$SEQ" "$D";; esac
    [ "$(objstate "$D")" = "$PR" ] || die 4 "STOP mf-rollback $G: entry $SEQ $D not restored"
    echo "$SEQ" >> "$MFD"; log "mf-rollback $SEQ [$G] $KIND $D -> $PR"; n=$((n+1))
  done < <(tac "$MF")
  [ "$G" = seat ] && rm -f "$K/seat.held"
  log "mf-rollback $G: $n entries restored";;
restart) T00=$(date +%s); echo "$T00 RESTART_S=${RESTART_S:-unset} ${1:-}" >> "$S/restart_s.log"
  EXE=${1:?exe}; [ -e "$K/seat.held" ] || die 3 "REFUSE restart: the seat hold is not in place"; needrun
  o=$(cat "$DBL_OWNERF"); [ "$o" = 104 ] || die 3 "REFUSE restart: state 104 is not KNOWN"
  # R4: the controller's per-invocation evidence dir $RUN/restarts/restart-<UTC>-<pid> with its stop record; the running
  # branch opens qm-shutdown.txt and logs "<RID>: qm shutdown 102 --timeout N"; $DBL_ST/restart.hardstop makes the
  # ACPI request expire and qm stop run (stop record "submitted: qm stop 102 rc=0")
  RID="restart-$(date -u +%Y%m%dT%H%M%SZ)-$$"; RD="$RUN/restarts/$RID"
  mkdir -p "$RUN/restarts" && mkdir "$RD" && echo "not submitted" > "$RD/stop" || die 4 "capture setup: $RD cannot be created; nothing submitted to VM 102"
  OLD=$(u102pid)
  if qpid > /dev/null; then : > "$RD/qm-shutdown.txt"
    if [ -e "$S/restart.hardstop" ]; then echo 'VM quit/powerdown failed - got timeout' > "$RD/qm-shutdown.txt"
      log "$RID: qm shutdown 102 --timeout 90: rc=255 after 90 s [VM quit/powerdown failed - got timeout] (its cap 100 s)"
      echo "intent (pre-gate; no submission recorded): qm stop 102 after the ACPI expiry" > "$RD/stop"; : > "$RD/qm-stop.txt"
      echo "submitted: qm stop 102 rc=0" > "$RD/stop"; log "$RID: qm stop 102 submitted: rc=0 []"
    else log "$RID: qm shutdown 102 --timeout 90: rc=0 after 1 s [] (its cap 100 s)"; fi
  fi
  stop102
  # R5: $DBL_ST/restart.failafter: the controller fails after its stop (a submission possible), before any terminal line
  [ -e "$S/restart.failafter" ] && die 4 "STOP restart: injected failure after the stop (double)"
  if [ "$EXE" = stopped ]; then log "restart stopped: VM 102 stopped in $(( $(date +%s) - T00 )) s; 102-gpu0r [$OLD] gone; final state 104 KNOWN with the guard live; guard observed nothing; $RID stop record [$(cat "$RD/stop")]"; exit 0; fi
  D63=$DBL_DD/63-l125-vm102-displays.conf; [ -f "$D63" ] || D63=$DBL_DD/62-l125-vm102-smoke22.conf
  line=$(sed -n 's/^ExecStart=\(.\)/\1/p' "$D63"); read -r -a ARGV <<<"$line"
  [ "$(sha "${ARGV[0]}")" = "$EXE" ] || die 4 "STOP restart: the unit's executable ${ARGV[0]} is not $EXE"
  date +%s > "$S/boot.epoch"
  setsid python3 -I -c 'import shlex,sys,os; a=shlex.split(open(sys.argv[1]).read()); os.execv(a[0], a)' "$S/showcmd.txt" < /dev/null > /dev/null 2>&1 &
  echo $! > "$S/qemu.pid"
  INV=$(od -An -N16 -tx1 /dev/urandom | tr -d ' \n'); echo "$INV" > "$S/units/qdev-host-device@102-gpu0r.inv"
  rm -f "$DBL_C102"; setsid "${ARGV[@]}" < /dev/null > "$S/standin-$INV.log" 2>&1 &
  NEW=$!; echo "$INV $NEW" > "$S/units/qdev-host-device@102-gpu0r"
  for _ in $(seq 50); do [ -S "$DBL_C102" ] && break; sleep 0.1; done; [ -S "$DBL_C102" ] || die 4 "STOP restart: no control socket"
  log "restart: done in $(( $(date +%s) - T00 )) s: 102-gpu0r [$OLD] -> [$NEW] exe ${EXE:0:16}; QEMU pid [] -> [$(cat "$S/qemu.pid")]; probe finished standby; final state 104 KNOWN with the guard live; guard observed nothing; $RID stop record [$(cat "$RD/stop")]";;
halted) # R11: the S102 R3 op (l125-stand.sh e13fa4c1, AppleVirgl main 0278973b9e): observation only, then 102.stage absent
  E=${1:-}; [ $# = 1 ] && [[ $E =~ ^[0-9]{9,11}$ ]] || die 2 "halted: EPOCH (unix seconds) of the in-guest halt request"
  needrun; [ "$E" -le "$(date +%s)" ] || die 3 "REFUSE halted: the halt epoch $E lies in the future; stage unchanged"
  ! qpid > /dev/null || die 4 "STOP halted: VM 102 is [running], not stopped; stage unchanged"
  P=$(u102pid); [ "$P" = 0 ] || die 4 "STOP halted: a 102-gpu0r runs (MainPID $P) although VM 102 is stopped; stage unchanged"
  grep -q 'Finished cleanup for 102' "$S/journal-system.txt" 2>/dev/null || die 4 "STOP halted: no qmeventd 'Finished cleanup for 102' since @$E; stage unchanged"
  S102=$(cat "$K/102.stage" 2>/dev/null); echo absent > "$K/102.stage"
  o=$(cat "$DBL_OWNERF" 2>/dev/null); [ "$o" = 104 ] || die 4 "STOP halted: state 104 is not KNOWN after 102.stage -> absent"
  log "halted: VM 102 stopped from inside its guest after $E (qm status stopped, 102-gpu0r MainPID 0, no 102 control server, qmeventd cleanup and no PVE stop task since @$E): 102.stage ${S102:0:16} -> absent; state 104: KNOWN";;
shot) [ "$(cat "$L/lock.state" 2>/dev/null)" = held ] || die 3 "REFUSE shot: not held"; T=${1:?tag}; P="$K/run-$T-half.png"; rm -f "$P"
  d=$(cat "$S/display" 2>/dev/null || echo on); m=$(cat "$S/shot.mode" 2>/dev/null || echo normal)
  if [ "$m" = fail-sleep ] && [[ $T == *-sleep[12] ]] && [[ $T != *pre-sleep* ]]; then log "shot $T: ctl rc=1 png rc=1 [frame: no capture]"; exit 3; fi
  if [ "$d" = off ] && [ "$m" != shot-when-off ] && [ "$m" != same ]; then log "shot $T: ctl rc=1 png rc=1 [frame: scanout off]"; exit 3; fi
  n=$(( $(cat "$S/shot.n" 2>/dev/null || echo 0) + 1 )); echo $n > "$S/shot.n"
  case $m in same) body=fixed;; garbage) body=garbage;; *) [ "$d" = off ] && body=black || body="frame-$n";; esac
  if [ "$m" = garbage ] && [[ $T == *wake* ]]; then printf 'not a png %s\n' "$n" > "$P"; else printf '\x89PNG\r\n\x1a\n%s\n' "$body" > "$P"; fi
  log "shot $T: ctl rc=0 png rc=0 [ok]";;
*) echo "unknown op $OP"; exit 2;;
esac
