#!/bin/bash
# l125-stand.sh - lane L125 (2026-12-09), the laptop (root@10.90.10.55) controller for the VM 102 HDMI display-1 run,
# G4 R4.  Base: L124's l124-stand.sh (sha256 6879379164c621b3…), ruled HOLD by
# AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261208T223437Z_QDEVHOST_L124_HDMI_VM102_RUNBOOK_CONTROLLER_G4_HOLD.md (findings
# F1-F12 below).  Helper: l125-procinv.py beside this file (read-only /proc + ss inventory; it signals nothing).
#
# Invariants (each enforced in code, named where):
#   * VM 104 is never stopped, restarted, reconfigured or switched to by a background worker.  104 is pinned by boot id +
#     PID + start time + executable sha256, the executable bound to the SMOKE-20 tar member (F6); every op re-checks it
#     (chk104) and a change latches PANEL.STOP (rc 5).
#   * Any uncertainty is a STOP, never a corrective move: the restart guard is passive (F1); a panel command writes a
#     durable in-flight latch BEFORE it is sent and clears it only after its real result, a KNOWN terminal state and a
#     fresh 104 check (F2).  While $K/PANEL.STOP exists every mutating op refuses (rc 4); only read-only ops run.
#   * Every failure propagates: no pipeline loses a producer or writer status (F12); a failed or partial collection is
#     never zero errors.
#   * Host files change only through the run manifest (F7, F8, F9): an allowlist of VM-102-scoped paths plus the
#     consented /usr/local/bin/qdev-panelctl (G2a) and /etc/v-aux/seat.conf (G2b).  The global disp template, 104's
#     files, the shared hook snippet and every other path are refused.  Each change records the prior object (absent,
#     regular file bytes + mode + owner, or symlink text + referent identity); rollback restores exactly that object,
#     never follows a link with chmod, and stops on a mismatch.
#   R3 (G4 R2 HOLD 20261209T064906Z, findings R3-1..R3-10): fail closed everywhere - a nonzero rc, an I/O failure or
#   an incomplete inventory (no "END rc=0") is a STOP; the stand flock is held by the operation itself for its whole
#   run (fd 9; a switch client in flight inherits it), no sleep holder; restart re-checks the latch, 104, the seat, the
#   owner record and its passive guard before every action, stops VM 102 by its PVE id (qm), never by a guest
#   address, and binds restart-102.sh to its S0 object; S0 admits exactly the expected processes, readers and
#   connections; 102 and the receiver are bound to receipted executables; stage takes exactly the five G3 members.
#   R4 (G4 R3 HOLD 20261209T071804Z, F1-F7): restart does its blocking reads, then gate() (no blocking call: latch,
#   guard alive and silent, owner record, budget), then the action at once; a guard that ended by itself is a STOP at
#   completion.  One budget helper, bounded(), wraps every producer and refuses at <= 1 s; unit and qm queries fail
#   closed on a failed producer.  The new 102 is certified by its panel_probe_finish record (this PID, this interval),
#   not by an early "standby".  unit-stop is a no-op only for a proven settled-inactive unit; the instance never
#   restarts itself (Restart=no).  Forward and reverse staging have separate names (.l125fwd/.l125rev), each checked
#   against its own expected object.  Guest classes keep hex status codes; only address-width hex is normalized.
#   R5 (G4 R4 HOLD 20261209T074113Z, F1 F2 F4 F6): the final state 104 runs with the guard live (complete()), the guard
#   is stopped last; the budget starts at command entry and keeps a KG-second kill reserve (timeout -k, process group);
#   unit-start records a run-owned start intent before submitting and binds the invocation it created; "settled" also
#   needs no queued job; guest classes normalize only hex values named as addresses by context (at/addr/ptr/...).
# Exit: 0 ok; 2 usage; 3 refused before any change / collection failed (not zero errors); 4 STOP; 5 104 changed (STOP).
#
# Ops (read-only unless marked *):
#   s0-pin104                    * pin 104 (writes $K/104.pin only; refuses if a pin exists)
#   chk104                       104 pin unchanged
#   s0-units / chk-units         record / compare the effective definition of 103, 104 and v-aux-seat (F4, F5)
#   seat-pin / seat-chk          * pin / check the running v-aux-seat daemon: identity, script object, effective conf (F4)
#   pin-client PATH SHA [pre]    * pin the one panel client
#   inventory                    qdev-host processes (argv parsed as getopt_long does), sockets, clients in flight (F5)
#   state EXP                    the KNOWN gate (F2, F5); 102 is the stage's executable, or absent at stage "absent"
#   drain                        no panel client in flight; no owner expectation (F10)
#   holders TAG                  card2 / memfd / dma-buf holders by object identity (F11)
#   disp-args                    102-disp1's argv names the same 102-gpu0r lessor/producer (U6b R5 gate 1)
#   lock-take / lock-release     * the stand claim (lock.state/lock.owner); every mutating op holds the flock (F3, R3-2)
#   run-new                      * a fresh run directory for the manifest (F8)
#   mf-put/mf-rm/mf-mkdir/mf-conn/mf-rollback/mf-show   * manifest ops (F7, F8, F10)
#   mk-disp-unit P / mk-gpu0r-dropin P   build the 102-scoped unit files in the run dir (no host change)
#   seat-hold / seat-release     * the v-aux-seat hold, through the manifest (F4, F12)
#   daemon-reload                * systemctl daemon-reload, checked
#   unit-start/unit-stop U       * only qdev-host-disp@102-disp1
#   stage TAR SHA SUMS M=SHA...  * the G3 package into /opt/uniq-vgpu after the tar, inner sums and member checks (F12)
#   restart EXPECT_EXE_SHA       * VM 102 cold restart; passive guard (F1, F12)
#   panel VMID                   * one switch with the in-flight latch (F2)
#   stop-show / stop-clear EXP REASON   the latch: show / clear after a read-only KNOWN resolution
#   g CMD / c1 PORTS OBJS ONLINE / guestlog TAG SINCE_EPOCH [BASE] / ourlog SINCE TAG [UNIT] / shot TAG   evidence (F12)
set -uo pipefail
umask 022
OP=${1:-}; shift || true
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=${L125_ROOT:-}                      # tests only: a fake host tree; "" on the laptop
PROC=${L125_PROC:-/proc}                 # tests only: a fake /proc for the inventory; the lock holder is always /proc
K=${L125_K:-$ROOT/root/uvg/l125}
INV=${L125_INV:-$HERE/l125-procinv.py}
R(){ printf '%s%s' "$ROOT" "$1"; }
LOCK=$(R /root/uvg/.stand-102.lock); L=$(R /root/gl-arm64-lane); LSTATE=$L/lock.state; LOWNER=$L/lock.owner
# R7 (L117 hook): the claim label; unset, it is L125 and every claim string is byte-identical to R6
LANE=${L125_LANE:-L125}; [[ $LANE =~ ^L[0-9]{1,4}$ ]] || { echo "l125-stand: L125_LANE [$LANE] is not L<digits>" >&2; exit 2; }
LATCH=$K/PANEL.STOP
OWNERF=$(R /run/qdev-host/display-owner); VAUXA=$(R /run/v-aux/active)
C104=/run/qdev-host/104-gpu0r/control.sock; C102=/run/qdev-host/102-gpu0r/control.sock
SOCKT=$(R /run/qdev-host)/%v-gpu0r/control.sock
EDP=/dev/dri/by-path/platform-ae01000.display-controller-card:eDP-1
# F6: the SMOKE-20 tar 8ba4954189828e35b3772468d19be8d9f214714839571ce5785c58b65ceb677a, member qdev/qdev-host, hashed from
# the verified archive itself (/srv/project/uniq-vgpu-arm64-smoke20-a2bc96412-20261206T230456Z, 2026-12-09)
SMOKE20_TAR_SHA=8ba4954189828e35b3772468d19be8d9f214714839571ce5785c58b65ceb677a
SMOKE20_QDEV_HOST_SHA=91703ab4b27473b4580022fc4e3a43d86d3870bb286a6a640b2a9d1ef214e62a
# R3-5: 102's S0 server is SMOKE-22's qdev/qdev-host: tar 23c01db1934d1ed1d5c1bc72cb9705305ae589a66b0f49d0c2ee1a68f35dc347
# (/srv/project/uniq-vgpu-arm64-smoke22-3f7ef5e96-20261208T045420Z), member hashed from the archive and equal to its
# PACKAGE-INNER-SHA256SUMS line
SMOKE22_QDEV_HOST_SHA=a870afca2138d1425b159dca2ce5244e3915eebe668c5b358c03a4497f81a345
# F4: the reviewed v-aux-seat source (laptop read-only snapshot 2026-12-08 07:27): conf() re-reads $CONF at every next/prev
SEAT_SRC_SHA=4fa32cb2cef394a88b3b24953302fd43f4f3e59f9fddfe661a04d56d4f55cbbe
SEATLINE='SWITCH_CMD="true l125-cutover-hold %s"'
GOPT=(-i /root/.ssh/osxpve_ed25519 -o BatchMode=yes -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR -o ConnectTimeout=10)
GH=dima@10.99.0.131                     # evidence only (g, c1, guestlog); R3-7: no override, never used by restart
DISPU=qdev-host-disp@102-disp1
mkdir -p "$K" || { echo "cannot create $K"; exit 3; }

ts(){ date -u +%FT%T.%3NZ; }
log(){ local m; m="$(ts) $OP: $*"; printf '%s\n' "$m"; printf '%s\n' "$m" >> "$K/l125.log" || { echo "LOG WRITE FAILED $K/l125.log"; exit 4; }; }
die(){ local rc=$1; shift; log "$*"; exit "$rc"; }
sha(){ local s; s=$(sha256sum < "$1" 2>/dev/null) || return 1; printf '%s' "${s:0:64}"; }
# durable small file: write, fsync, rename, fsync the directory, read back
dput(){ local f=$1 t; t="$1.tmp.$$"; printf '%s\n' "$2" > "$t" && sync "$t" && mv -f "$t" "$f" && sync "$(dirname "$f")" && [ "$(cat "$f")" = "$2" ]; }
# every known panel client binary: the pinned one, the S0 copies (client-shas.txt) and SMOKE-20's qdev/qdev-panelctl
SMOKE20_PANELCTL_SHA=9ae306a836e38dc3d5058a2f75342e89480fe947323ec5bbaf596d60e824d56a
clientshas(){ printf '%s ' "$SMOKE20_PANELCTL_SHA" $(awk '{print $2}' "$K/panelctl.pin" 2>/dev/null) $(cat "$K/client-shas.txt" 2>/dev/null); }
# R4-F2: the one bound for every producer.  DL is the op's deadline (epoch s; restart sets it); bounded SECS CMD runs CMD
# under timeout min(SECS, remaining) and refuses (rc 124, CMD not run) when 1 s or less remains: timeout never gets 0
# R5-F2: KG seconds of the budget are reserved for the forced end: timeout sends TERM at t and KILL KG s later, to its
# whole process group, so a producer that ignores TERM (and its children) is gone by t + KG <= the deadline
DL=""; KG=2
bounded(){ local t=$1 n; shift
  if [ -n "$DL" ]; then n=$(( DL - $(date +%s) - KG ))
    [ "$n" -gt 1 ] || { printf 'bounded: budget spent (%s s left after the %s s kill reserve) for [%s]\n' "$n" "$KG" "$1" >&2; return 124; }
    [ "$n" -lt "$t" ] && t=$n; fi
  timeout -k "$KG" "$t" "$@"; }
inv(){ bounded 60 env L125_PROC="$PROC" L125_ROOT="$ROOT" L125_CLIENT_SHAS="$(clientshas)" python3 -I "$INV" "$@"; }
ident(){ inv ident "$1"; }
latch(){ # F2: the durable stop; the first reason is kept, later ones appended
  if [ -e "$LATCH" ]; then printf '%s %s\n' "$(ts)" "$*" >> "$LATCH"; sync "$LATCH"; else dput "$LATCH" "$(ts) $*" || { echo "LATCH WRITE FAILED"; exit 4; }; fi; }
nolatch(){ [ ! -e "$LATCH" ] || die 4 "REFUSE: $LATCH exists ($(head -1 "$LATCH")); resolve the state read-only and use stop-clear"; }
# R4-F2/F4: unit queries succeed or fail; a failed or empty query is never read as "no process" / "inactive"
unitpid(){ local o; o=$(bounded 10 systemctl show -p MainPID --value "$1") || return 1; [[ $o =~ ^[0-9]+$ ]] || return 1; printf '%s' "$o"; }
unitstate(){ local o; o=$(bounded 10 systemctl show -p ActiveState --value "$1") || return 1; [[ $o =~ ^[a-z-]+$ ]] || return 1; printf '%s' "$o"; }
qmst(){ local o; o=$(bounded 10 qm status 102 9>&- 8>&-) || return 1; o=$(sed -n 's/^status: //p' <<<"$o")
  [ "$o" = running ] || [ "$o" = stopped ] || return 1; printf '%s' "$o"; }
qmpid(){ local o; o=$(bounded 10 qm status 102 --verbose 9>&- 8>&-) || return 1; o=$(sed -n 's/^pid: //p' <<<"$o")
  [ -z "$o" ] || [[ $o =~ ^[0-9]+$ ]] || return 1; printf '%s' "$o"; }
# R6-F4: ONE coherent observation of a unit: ActiveState, SubState, MainPID, Job and InvocationID from a single
# systemctl show; each of the five keys exactly once and well formed, else the read failed.  Sets UA USUB UP UJ UI.
ushow(){ local o k v seen=" "; UA="" USUB="" UP="" UJ="" UI=""
  o=$(bounded 10 systemctl show -p ActiveState,SubState,MainPID,Job,InvocationID "$1") || return 1
  while IFS='=' read -r k v; do
    case "$seen" in *" $k "*) return 1;; esac; seen+="$k "
    case $k in ActiveState) UA=$v;; SubState) USUB=$v;; MainPID) UP=$v;; Job) UJ=$v;; InvocationID) UI=$v;; *) return 1;; esac
  done <<<"$o"
  [ "$(wc -w <<<"$seen")" = 5 ] && [[ $UA =~ ^[a-z-]+$ ]] && [[ $USUB =~ ^[a-z-]+$ ]] && [[ $UP =~ ^[0-9]+$ ]] \
    && [[ $UJ =~ ^[0-9]*$ ]] && [[ $UI =~ ^[0-9a-f]*$ ]]; }
# settled, judged from that one observation only: inactive or failed, MainPID 0 and no job (pre-start, no-op, post-stop)
settled_now(){ { [ "$UA" = inactive ] || [ "$UA" = failed ]; } && [ "$UP" = 0 ] && [ -z "$UJ" ]; }
settled(){ ushow "$1" && settled_now; }

# ---- 104 (F2, F6) ---------------------------------------------------------------------------------------------------
chk104(){ local B P S E S0 P0 B0 E0 cur
  read -r B0 P0 S0 E0 < "$K/104.pin" 2>/dev/null || { latch "104: no pin"; die 5 "STOP 104: no pin ($K/104.pin)"; }
  P=$(unitpid qdev-host-device@104-gpu0r) || { latch "104: the MainPID query failed (104 unverified)"; die 4 "STOP 104: the MainPID query failed or was cut by the budget; 104 is unverified (not claimed changed)"; }
  cur=$(ident "$P" 2>/dev/null) || cur="gone"
  E=$(sha "$PROC/$P/exe") || E=unreadable
  [ "$P" = "$P0" ] && [ "$cur" = "$B0 $P0 $S0" ] && [ "$E" = "$E0" ] && [ "$E" = "$SMOKE20_QDEV_HOST_SHA" ] || {
    latch "104 identity changed: pin [$B0 $P0 $S0 ${E0:0:16}] now [$cur ${E:0:16}] MainPID $P"
    die 5 "STOP 104 identity changed: pin [$B0 $P0 $S0 ${E0:0:16}] now [$cur ${E:0:16}]; do not touch 104; re-admission needed"; }; }

# ---- effective unit definitions (F4 recheck, F5) ----------------------------------------------------------------------
UNITS_WATCH="qdev-host-device@103-gpu0r qdev-host-device@104-gpu0r v-aux-seat"
units_now(){ local u
  for u in $UNITS_WATCH; do
    printf '== %s\n' "$u"
    bounded 20 systemctl show "$u" -p FragmentPath -p DropInPaths -p ExecStart -p ExecStartPre -p ExecStartPost -p ExecStop \
      -p ExecStopPost -p ExecReload -p ExecCondition -p Environment -p EnvironmentFiles -p ActiveState || return 1
  done; }
chk_units(){ local f="$K/units-now.txt"
  units_now > "$f" || die 4 "STOP chk-units: systemctl show failed"
  # MainPID/ActiveState of 103 may not change either: the whole record must equal S0's
  cmp -s "$K/units-s0.txt" "$f" || die 4 "STOP chk-units: the effective definition of [$UNITS_WATCH] differs from S0 ($(diff "$K/units-s0.txt" "$f" | head -3 | paste -sd'|'))"; }

# ---- v-aux-seat (F4) ------------------------------------------------------------------------------------------------
seat_ident(){ # "BOOT PID START SCRIPT CONF": the running daemon, its script object (fd 255) and its effective conf path
  local P id cmd scr fdt conf env
  P=$(unitpid v-aux-seat) || return 1; [ -n "$P" ] && [ "$P" != 0 ] || return 1
  id=$(ident "$P") || return 1
  mapfile -d '' -t cmd < "$PROC/$P/cmdline" || return 1
  [ "${#cmd[@]}" -ge 3 ] && [ "$(basename "${cmd[0]}")" = bash ] && [ "${cmd[-1]}" = run ] || return 1
  scr=${cmd[-2]}
  fdt=$(readlink "$PROC/$P/fd/255") || return 1
  [ "${fdt#"$ROOT"}" = "$scr" ] || return 1
  [ "$(sha "$PROC/$P/fd/255")" = "$SEAT_SRC_SHA" ] || return 1
  env=$(tr '\0' '\n' < "$PROC/$P/environ") || return 1
  conf=$(printf '%s\n' "$env" | sed -n 's/^VAUX_SEAT_CONF=//p' | tail -1); conf=${conf:-/etc/v-aux/seat.conf}
  printf '%s %s %s' "$id" "$scr" "$conf"; }
seat_chk(){ local cur pin; pin=$(cat "$K/seat.pin" 2>/dev/null) || die 4 "STOP seat: no pin"
  cur=$(seat_ident) || cur="unidentified"
  [ "$cur" = "$pin" ] || die 4 "STOP seat: the v-aux-seat daemon is not the pinned one: pin [$pin] now [$cur]"
  if [ -e "$K/seat.held" ]; then
    [ "$(cat "$(R /etc/v-aux/seat.conf)" 2>/dev/null)" = "$SEATLINE" ] || die 4 "STOP seat: the hold is no longer in $(R /etc/v-aux/seat.conf)"
  fi; }

# ---- the panel client (F2) ------------------------------------------------------------------------------------------
pc(){ local PP PS M; read -r PP PS M < "$K/panelctl.pin" 2>/dev/null || die 4 "STOP no pinned client"
  [ "$(sha "$PP")" = "$PS" ] || die 4 "STOP pinned client $PP is no longer ${PS:0:16}"; printf '%s %s' "$PP" "${M:-new}"; }
pcargs=(--owner-file "$OWNERF" --sockets "$SOCKT" --timeout 1000)

# ---- inventory / state (F5) -----------------------------------------------------------------------------------------
INVF=""; INVWHY=""
inventory(){ # R3-3: rc 0 only for a complete inventory: helper rc 0 and its last line "END rc=0"
  local r; INVF="$K/inventory-$(date -u +%H%M%S.%N).txt"; inv inventory > "$INVF"; r=$?
  [ $r = 0 ] && [ "$(tail -n 1 "$INVF")" = "END rc=0" ] && return 0
  INVWHY="inventory incomplete: rc=$r, last line [$(tail -n 1 "$INVF" 2>/dev/null)], $(grep '^UNINSPECTABLE' "$INVF" 2>/dev/null | paste -sd';')"
  return 1; }
needinv(){ inventory || die 4 "STOP $OP: $INVWHY"; }
dispid(){ cat "$K/disp.pin" 2>/dev/null; }            # "PID START" of the receiver this run started (R3-8), or empty
unadmitted_io(){ # R3-4: direct protocol users and connections other than the run's own receiver; prints them
  local l pid st cp d; d=$(dispid)
  while read -r l; do pid=$(sed 's/^READER pid=\([0-9]*\) start=\([0-9]*\) .*/\1 \2/' <<<"$l")
    [ -n "$d" ] && [ "$pid" = "$d" ] || echo "reader [$l]"; done < <(grep '^READER ' "$INVF")
  while read -r l; do cp=$(sed 's/.* client_pids=//' <<<"$l")
    [ -n "$d" ] && [ "$cp" = "${d% *}" ] || echo "connection [$l]"; done < <(grep '^CONN ' "$INVF"); }
known_layout(){ # reads $INVF and $K/102.stage; prints reasons; rc 0 when the layout is the admitted one
  local ok=0 B0 P0 S0 E0 n104 n102 nk l S102 io
  read -r B0 P0 S0 E0 < "$K/104.pin"; S102=$(cat "$K/102.stage" 2>/dev/null) || S102=unpinned
  grep -q '^UNINSPECTABLE' "$INVF" && { echo "uninspectable: $(grep '^UNINSPECTABLE' "$INVF" | paste -sd';')"; ok=1; }
  grep -q '^INFLIGHT' "$INVF" && { echo "client in flight: $(grep '^INFLIGHT' "$INVF" | paste -sd';')"; ok=1; }
  io=$(unadmitted_io); [ -z "$io" ] || { echo "unadmitted protocol user: $(paste -sd';' <<<"$io")"; ok=1; }
  grep -q '^QDEV .* parse=ERR' "$INVF" && { echo "argv not understood: $(grep 'parse=ERR' "$INVF" | paste -sd';')"; ok=1; }
  nk=$(grep -c '^QDEV .* kms=[^-]' "$INVF")
  # 104: exactly the pinned line (identity, executable, argv including its connect/disconnect callbacks)
  n104=$(grep -c -x -F -- "$(cat "$K/104.line" 2>/dev/null || echo unpinned)" "$INVF")
  # 102: its stage's executable (S0/rollback: SMOKE-22; after S4: the G3 member), never another one
  n102=$(grep -E -c "^QDEV .* sha=$S102 parse=ok kms=[^-][^ ]* standby=1 control=$C102 " "$INVF")
  [ "$(grep -E -c "^QDEV .* control=$C102 " "$INVF")" = "$n102" ] || { echo "a 102 control server that is not the $S102 stage executable"; ok=1; }
  [ "$n104" = 1 ] || { echo "104: the pinned server line is not present exactly once ($n104)"; ok=1; }
  if [ "$S102" = absent ]; then   # the stage in which VM 102 is stopped (S0 today; after a revert to it)
    [ "$n102" = 0 ] && [ "$nk" = 1 ] || { echo "panel servers: $nk; 102 must be absent at this stage"; ok=1; }
  else
    [ "$n102" = 1 ] && [ "$nk" = 2 ] || { echo "panel servers: $nk, 102 standby servers $n102 (exactly 104 + one 102 standby)"; ok=1; }
  fi
  # every --kms server and every gpu0r control socket: one listener, and it is that server
  while read -r l; do
    local pid ctl; pid=$(sed 's/^QDEV pid=\([0-9]*\) .*/\1/' <<<"$l"); ctl=$(sed 's/.* control=\([^ ]*\) .*/\1/' <<<"$l")
    [ "$(grep -c "^SOCK path=$ctl pids=$pid$" "$INVF")" = 1 ] || { echo "server $pid: $ctl is not served by it alone"; ok=1; }
  done < <(grep '^QDEV .* kms=[^-]' "$INVF")
  while read -r l; do
    local pth pids; pth=$(sed 's/^SOCK path=\([^ ]*\) .*/\1/' <<<"$l"); pids=$(sed 's/.* pids=//' <<<"$l")
    grep -q "^QDEV pid=$pids .* control=$pth " "$INVF" || { echo "socket $pth: listener [$pids] is not its qdev-host"; ok=1; }
  done < <(grep -E '^SOCK path=/run/qdev-host/[0-9]+-gpu0r/control.sock ' "$INVF")
  return $ok; }
ask(){ bounded 5 socat -t 4 - "UNIX-CONNECT:$(R "$1")" <<<'panel status' > "$K/ask.tmp" 2>/dev/null 9>&- 8>&-; local r=$?; head -1 "$K/ask.tmp" || return 3; return $r; }
state(){ # rc 0 KNOWN: EXP owns, the other gpu0r is standby (or absent when allowed), nothing in flight or unknown
  local EXP=$1 OTH REC VA PP M PCS r rcc ok=0 why="" a104 a102 lay
  case $EXP in 104) OTH=102;; 102) OTH=104;; *) die 2 "state: 104|102";; esac
  chk104
  read -r PP M <<<"$(pc)"
  REC=$(cat "$OWNERF" 2>/dev/null) || REC="<missing>"; VA=$(cat "$VAUXA" 2>/dev/null) || VA="<missing>"
  # R3-3: an incomplete inventory, a wrong record/v-aux or a wrong layout ends here, before any socket traffic
  if ! inventory; then ok=1; why+="$INVWHY; "
  else lay=$(known_layout "${2:-}") || { ok=1; why+="$lay; "; }; fi
  [[ $REC =~ ^[0-9]+$ ]] && [ "$REC" = "$EXP" ] || { ok=1; why+="record [$REC]; "; }
  [ "$VA" = "$EXP" ] || { ok=1; why+="v-aux [$VA]; "; }
  if [ $ok != 0 ]; then
    printf '== %s state %s: record=%s v-aux=%s, no status traffic sent (%s)\n' "$(ts)" "$EXP" "$REC" "$VA" "$why" >> "$K/state.log" || die 4 "STOP: state.log write failed"
    log "state $EXP: NOT KNOWN (no status sent): $why"; return 1; fi
  PCS=$(bounded 20 "$PP" "${pcargs[@]}" status 2>&1 9>&- 8>&-); rcc=$?
  [ $rcc = 0 ] || { ok=1; why+="client rc=$rcc; "; }
  grep -q -x "display-owner=$EXP instance=owner socket=$(R "/run/qdev-host/$EXP-gpu0r/control.sock")" <<<"$PCS" || { ok=1; why+="client [$(head -1 <<<"$PCS")]; "; }
  grep -q -i -E 'waiting|ambiguous|unknown|gone|error|silent|timed out|timeout|cannot be probed' <<<"$PCS" && { ok=1; why+="client not terminal; "; }
  a104=$(ask $C104); r=$?
  if [ "$EXP" = 104 ]; then [ $r = 0 ] && [ "$a104" = owner ]; else [ $r = 0 ] && [ "$a104" = standby ]; fi || { ok=1; why+="104 answered [$a104] rc=$r; "; }
  if [ "$(cat "$K/102.stage" 2>/dev/null)" = absent ]; then a102="<absent at this stage>"   # layout already proved none
  else a102=$(ask $C102); r=$?
    if [ "$EXP" = 102 ]; then [ $r = 0 ] && [ "$a102" = owner ]; else [ $r = 0 ] && [ "$a102" = standby ]; fi || { ok=1; why+="102 answered [$a102] rc=$r; "; }
  fi
  chk104
  { printf '== %s state %s: record=%s v-aux=%s client rc=%s 104=[%s] 102=[%s] inventory %s\n' "$(ts)" "$EXP" "$REC" "$VA" "$rcc" "$a104" "$a102" "$INVF"; printf '%s\n' "$PCS"; } >> "$K/state.log" \
    || die 4 "STOP: state.log write failed"
  log "state $EXP: $([ $ok = 0 ] && echo KNOWN || echo "NOT KNOWN: $why")"
  return $ok; }
drain(){ # R3-3/4: a complete inventory with no client, no unadmitted reader and no unadmitted connection; else STOP
  local i busy=""
  for i in $(seq $(( ${DRAIN_S:-35} * 2 ))); do
    needinv
    busy="$(grep '^INFLIGHT' "$INVF")$(unadmitted_io)"; [ -z "$busy" ] && break; sleep 0.5; done
  [ -z "$busy" ] || die 4 "STOP drain: still in flight after ${DRAIN_S:-35} s: $(paste -sd';' <<<"$busy"); resolve by hand"
  return 0; }

# ---- the stand lock (F3, R3-2) --------------------------------------------------------------------------------------
# The claim (lock.state=held, lock.owner=L125 + our claim id) marks the stand ours between operations, as the other
# lanes read it.  The flock itself is held by each mutating operation for its whole run on fd 9 - nothing expires
# while an operation changes the stand; a switch client still in flight inherits fd 9, so the flock stays held until
# that client really ended (lock-release and every later mutating op then refuse).  No holder process, no signal.
claimed(){ local c; c=$(cat "$K/lock.claim" 2>/dev/null) || return 1
  [ "$(cat "$LSTATE" 2>/dev/null)" = held ] && [ "$(cat "$LOWNER" 2>/dev/null)" = "$LANE $c" ]; }
needheld(){ claimed || die 3 "REFUSE: the stand is not claimed by $LANE (lock.state/lock.owner)"; }
standlock(){ exec 9>>"$LOCK" || die 3 "REFUSE: cannot open $LOCK"
  flock -n 9 || die 3 "REFUSE: the stand flock is busy (an operation or a client it started is still running, or another lane)"
  needheld; }
oplock(){ exec 8>>"$K/op.lock" && flock -n 8 || die 3 "REFUSE: another l125-stand op is running (op.lock)"; }
mutate(){ oplock; standlock; nolatch; chk104; chk_units; }

# ---- the manifest (F7, F8, F9, F10) ---------------------------------------------------------------------------------
RUN=$(cat "$K/current-run" 2>/dev/null)
MF=${RUN:+$RUN/manifest}; MFD=${RUN:+$RUN/manifest.done}
allowed(){ case $1 in
    /etc/systemd/system/qdev-host-disp@102-disp1.service|/etc/qdev-host/units/disp/102-disp1.env|/run/qdev-host/102-gpu0r-display.env) ;;
    /etc/qdev-host/units/disp) ;;   # only created when absent (mf-mkdir refuses an existing path), removed empty at rollback
    /etc/systemd/system/qdev-host-device@102-gpu0r.service.d/62-l125-vm102-smoke22.conf) ;;
    /etc/systemd/system/qdev-host-device@102-gpu0r.service.d/63-l125-vm102-displays.conf) ;;
    /etc/systemd/system/qdev-host-device@102-gpu0r.service.d/90-l125-display-env.conf) ;;
    /etc/systemd/system/qdev-host-device@102-gpu0r.service.d/64-l117-isolation.conf) ;;   # R7 (L117 hook): its window only
    /usr/local/bin/qdev-panelctl|/etc/v-aux|/etc/v-aux/seat.conf) ;;
    *) return 1;; esac; }
objstate(){ # the object at $1: absent | file:SHA:MODE:UID:GID | link:B64TEXT:REFSHA:REFMODE:REFUID:REFGID | dir:MODE:UID:GID | other
  local p=$1 t rs
  if [ -L "$p" ]; then t=$(readlink "$p" | base64 -w0)
    if [ -f "$p" ]; then rs="$(sha "$p"):$(stat -L -c '%a:%u:%g' "$p")"; else rs="-:-:-:-"; fi
    printf 'link:%s:%s' "$t" "$rs"
  elif [ -f "$p" ]; then printf 'file:%s:%s' "$(sha "$p")" "$(stat -c '%a:%u:%g' "$p")"
  elif [ -d "$p" ]; then printf 'dir:%s' "$(stat -c '%a:%u:%g' "$p")"
  elif [ -e "$p" ]; then printf other
  else printf absent; fi; }
# ---- R7: the S3 compute steps as functions, used by the mutating ops AND by the read-only S0 precheck --------------
# Each prints its refusal reason and returns 3, or writes OUT and returns 0.  Nothing here changes the host.
noncomment(){ grep -v -E '^[[:space:]]*([#;]|$)' "$1"; }
dropin_compute(){ # SRC OUT P: the 63 drop-in = the 62 one with ONLY its one non-comment ExecStart=<command> line edited
  local S=$1 O=$2 P=$3 n L OLD E tok R1='display-ppi=212${QDEV_DISPLAY_PLUGIN_SUFFIX}' R2='--kms-standby $QDEV_DISPLAY_ARGS'
  [ -f "$S" ] && [ ! -L "$S" ] || { echo "$S is not a regular file"; return 3; }
  # counted as systemd reads them (leading blanks, blanks around '='); an empty ExecStart= is the reset, not a command
  n=$(grep -n -E '^[[:space:]]*ExecStart[[:space:]]*=[[:space:]]*[^[:space:]]' "$S" | cut -d: -f1)
  [ -n "$n" ] && [ "$(wc -l <<<"$n")" = 1 ] || { echo "the non-comment ExecStart=<command> line of $S is not unique ($(wc -w <<<"$n"))"; return 3; }
  sed -n "${n}p" "$S" | grep -q -E '^ExecStart=[^[:space:]].*[^\\]$' || { echo "line $n of $S is not the plain one-line form ExecStart=<command>"; return 3; }
  L=$(sed -n "${n}p" "$S")
  OLD=$(grep -o '/opt/uniq-vgpu/main-package-[^/ ]*SMOKE-22' <<<"$L" | sort -u)
  [ -n "$OLD" ] && [ "$(wc -l <<<"$OLD")" = 1 ] || { echo "the SMOKE-22 package dir on the ExecStart line is not unique"; return 3; }
  # comments are not configuration: each token must occur exactly once among the NON-comment lines, on that line
  for tok in 'display-ppi=212' '--kms-standby'; do
    [ "$(noncomment "$S" | grep -o -F -- "$tok" | wc -l)" = 1 ] && [ "$(grep -o -F -- "$tok" <<<"$L" | wc -l)" = 1 ] \
      || { echo "$tok is not exactly once in the non-comment lines of $S, on its ExecStart line"; return 3; }
  done
  [ "$(noncomment "$S" | grep -c -F -- "$OLD")" = 1 ] || { echo "a non-comment line other than ExecStart names $OLD (it would stay on SMOKE-22)"; return 3; }
  E=${L//"$OLD"/"$P"}; E=${E/display-ppi=212/$R1}; E=${E/--kms-standby/$R2}
  E="$E" awk -v n="$n" 'NR==n{print ENVIRON["E"]; next}{print}' "$S" > "$O" || { echo "writing $O failed"; return 3; }
  # exactly that one line differs, from L to E
  [ "$(diff "$S" "$O" | grep -c '^[<>]')" = 2 ] && [ "$(diff "$S" "$O" | sed -n 's/^< //p')" = "$L" ] && [ "$(diff "$S" "$O" | sed -n 's/^> //p')" = "$E" ] \
    || { echo "the computed drop-in differs from the 62 one by more than its ExecStart line"; return 3; }
  return 0; }
disp_unit_compute(){ # TEMPLATE OUT P: the instance file (ExecStart -> the package's qdev-disp, Restart=no)
  local T=$1 O=$2 P=$3
  [ "$(grep -c -x 'ExecStart=/usr/bin/qdev-disp $QDEV_ARGS' "$T")" = 1 ] || { echo "the template's ExecStart line is not the reviewed one"; return 3; }
  [ "$(grep -c -x 'Restart=on-failure' "$T")" = 1 ] || { echo "the template's Restart= line is not the reviewed one"; return 3; }
  awk -v e="ExecStart=$P/qdev/qdev-disp \$QDEV_ARGS" '$0=="ExecStart=/usr/bin/qdev-disp $QDEV_ARGS"{print e; next}
       $0=="Restart=on-failure"{print "Restart=no"; next}{print}' "$T" > "$O" || { echo "writing $O failed"; return 3; }
  [ "$(diff "$T" "$O" | grep -c '^[<>]')" = 4 ] || { echo "more than the ExecStart and Restart lines differ"; return 3; }
  return 0; }
stage_verify(){ # DIR TAR SUMS MEMBER=SHA...: DIR is exactly the tar's top directory: the same entries, the inner sums and
  # every named member hash; used to accept a package this controller placed earlier (an R7 repeat) - never to repair it
  local D=$1 T=$2 SUMS=$3 N m; shift 3; N=$(basename "$D")
  [ -d "$D" ] && [ ! -L "$D" ] || { echo "$D is not a directory"; return 3; }
  diff <(bounded 120 tar --zstd -tf "$T" | sed 's#/$##' | LC_ALL=C sort) <(cd "$(dirname "$D")" && find "$N" | LC_ALL=C sort) > /dev/null \
    || { echo "$D does not hold exactly the tar's entries"; return 3; }
  ( cd "$D" && sha256sum -c --quiet "$SUMS" ) > /dev/null 2>&1 || { echo "$D fails its $SUMS"; return 3; }
  for m in "$@"; do [ "$(sha "$D/${m%%=*}")" = "${m#*=}" ] || { echo "$D/${m%%=*} is not ${m#*=}"; return 3; }; done
  return 0; }
needrun(){ [ -n "$RUN" ] && [ -d "$RUN" ] && [ -f "$MF" ] || die 3 "REFUSE: no current run (run-new)"; }
mfseq(){ printf '%d' $(( $(wc -l < "$MF") + 1 )); }
mfadd(){ # R3-6: the entry is durable and read back before its change is made; otherwise nothing is changed
  printf '%s\n' "$*" >> "$MF" && sync "$MF" && [ "$(tail -n 1 "$MF")" = "$*" ] \
    || die 4 "STOP: the manifest entry [$*] could not be written and read back; its change was not made"; }
mf_put(){ # GROUP SRC DEST MODE [replace]
  local G=$1 SRC=$2 D=$3 MODE=$4 REP=${5:-} P PR SEQ NS T
  allowed "$D" || die 3 "REFUSE mf-put: $D is not an admitted path"
  P=$(R "$D"); [ -d "$(dirname "$P")" ] || die 3 "REFUSE mf-put: $(dirname "$P") does not exist"
  [ -f "$SRC" ] && [ ! -L "$SRC" ] || die 3 "REFUSE mf-put: $SRC is not a regular file"
  PR=$(objstate "$P")
  case $PR in absent) ;; file:*|link:*) [ "$REP" = replace ] || die 3 "REFUSE mf-put: $D exists ($PR); a pre-existing path is not admitted";;
    *) die 3 "REFUSE mf-put: $D is $PR";; esac
  NS=$(sha "$SRC"); SEQ=$(mfseq); T="$P.l125fwd"   # R4-F5: the forward staging name (the restore uses .l125rev)
  for x in "$T" "$P.l125rev"; do [ ! -e "$x" ] && [ ! -L "$x" ] || die 4 "STOP mf-put: a stale $x exists"; done
  case $PR in file:*) cp --preserve=mode,ownership,timestamps "$P" "$RUN/bk.$SEQ" && [ "$(sha "$RUN/bk.$SEQ")" = "$(cut -d: -f2 <<<"$PR")" ] \
                        || die 4 "STOP mf-put: backup of $D failed";; esac
  mfadd "$SEQ	$G	put	$D	$PR	file:$NS:$MODE"       # recorded before the change: an interruption leaves it rollable
  cp "$SRC" "$T" && chmod "$MODE" "$T" && sync "$T" && [ "$(sha "$T")" = "$NS" ] && mv -T -f "$T" "$P" && sync "$(dirname "$P")" \
    || { rm -f "$T"; die 4 "STOP mf-put: writing $D failed (entry $SEQ recorded; mf-rollback $G restores it)"; }
  [ "$(objstate "$P")" = "file:$NS:$MODE:$(stat -c '%u:%g' "$P")" ] || die 4 "STOP mf-put: $D is not the written object"
  log "mf-put $SEQ [$G] $D: $PR -> file:${NS:0:16} mode $MODE"; }
mf_rm(){ # GROUP DEST
  local G=$1 D=$2 P PR SEQ; allowed "$D" || die 3 "REFUSE mf-rm: $D is not an admitted path"
  P=$(R "$D"); PR=$(objstate "$P"); SEQ=$(mfseq)
  case $PR in file:*) cp --preserve=mode,ownership,timestamps "$P" "$RUN/bk.$SEQ" && [ "$(sha "$RUN/bk.$SEQ")" = "$(cut -d: -f2 <<<"$PR")" ] \
                        || die 4 "STOP mf-rm: backup of $D failed";;
    link:*) ;; *) die 3 "REFUSE mf-rm: $D is $PR";; esac
  mfadd "$SEQ	$G	rm	$D	$PR	absent"
  rm -f "$P" && sync "$(dirname "$P")" && [ "$(objstate "$P")" = absent ] || die 4 "STOP mf-rm: removing $D failed"
  log "mf-rm $SEQ [$G] $D ($PR)"; }
mf_mkdir(){ local G=$1 D=$2 P SEQ; allowed "$D" || die 3 "REFUSE mf-mkdir: $D is not an admitted path"
  P=$(R "$D"); [ "$(objstate "$P")" = absent ] || die 3 "REFUSE mf-mkdir: $D exists"; SEQ=$(mfseq)
  mfadd "$SEQ	$G	mkdir	$D	absent	dir"
  mkdir -m 755 "$P" && sync "$(dirname "$P")" || die 4 "STOP mf-mkdir: $D failed"; log "mf-mkdir $SEQ [$G] $D"; }
FORCE=$(R /sys/kernel/debug/dri/2/HDMI-A-1/force); CONNST=$(R /sys/class/drm/card2-HDMI-A-1/status)
force_of(){ case $1 in off) echo off;; detect) echo unspecified;; on) echo on;; on-digital) echo digital;; *) return 1;; esac; }
write_of(){ case $1 in off) echo off;; unspecified) echo detect;; on) echo on;; digital) echo on-digital;; *) return 1;; esac; }
conn_write(){ local w=$1 want i; want=$(force_of "$w") || return 1
  printf '%s\n' "$w" > "$CONNST" || return 1
  for i in $(seq 40); do [ "$(cat "$FORCE" 2>/dev/null)" = "$want" ] && return 0; sleep 0.05; done; return 1; }
mf_conn(){ # GROUP off|detect: the HDMI-A-1 force state, its prior value recorded (F10)
  local G=$1 V=$2 PR SEQ; force_of "$V" > /dev/null || die 2 "mf-conn: off|detect"
  PR=$(cat "$FORCE" 2>/dev/null) && write_of "$PR" > /dev/null || die 3 "REFUSE mf-conn: the force state [$PR] of HDMI-A-1 is not readable ($FORCE)"
  SEQ=$(mfseq); mfadd "$SEQ	$G	conn	HDMI-A-1	force:$PR	force:$(force_of "$V")"
  conn_write "$V" || die 4 "STOP mf-conn: writing $V failed or not observed (force now [$(cat "$FORCE" 2>/dev/null)]; entry $SEQ recorded)"
  log "mf-conn $SEQ [$G] HDMI-A-1: force $PR -> $(cat "$FORCE")"; }
restore_entry(){ # SEQ KIND DEST PRIOR AFTER: back to PRIOR; rc 0 done, else a message and rc 4
  local SEQ=$1 KIND=$2 D=$3 PR=$4 AF=$5 P CUR T txt
  if [ "$KIND" = conn ]; then CUR="force:$(cat "$FORCE" 2>/dev/null)"
    # already the run's original state (e.g. C4 ended at detect): no transient unplug during the rollback
    [ "$CUR" = "$PR" ] || [ "$CUR" = "${ORIGC:-x}" ] && return 0
    [ "$CUR" = "$AF" ] || { echo "HDMI-A-1 is [$CUR], neither ours [$AF] nor the original [$PR]"; return 4; }
    conn_write "$(write_of "${PR#force:}")" || { echo "restoring the force state ${PR#force:} failed"; return 4; }
    return 0; fi
  P=$(R "$D"); local FW="$P.l125fwd"; T="$P.l125rev"
  # R4-F5: two staging names, each verified against its own expected object.  The forward put's ($FW) must be exactly
  # this entry's new content; the reverse restore's ($T) exactly the recorded prior object (bytes, or link text).  Our
  # own is removed and the step resumes; anything else (partial or foreign) is left for inspection, entry open
  if [ "$KIND" = put ] && { [ -e "$FW" ] || [ -L "$FW" ]; }; then
    [ -f "$FW" ] && [ ! -L "$FW" ] && [ "$(sha "$FW")" = "$(cut -d: -f2 <<<"$AF")" ] \
      || { echo "the forward staging object $FW is not this entry's new content (partial or foreign); left, entry open"; return 4; }
    rm -f "$FW" && [ ! -e "$FW" ] || { echo "removing $FW failed"; return 4; }
  fi
  if [ -e "$T" ] || [ -L "$T" ]; then
    case $PR in
      file:*) [ -f "$T" ] && [ ! -L "$T" ] && [ "$(sha "$T")" = "$(cut -d: -f2 <<<"$PR")" ];;
      link:*) [ -L "$T" ] && [ "$(readlink "$T" | base64 -w0)" = "$(cut -d: -f2 <<<"$PR")" ];;
      *) false;; esac || { echo "the reverse staging object $T is not the recorded prior object (partial or foreign); left, entry open"; return 4; }
    rm -f "$T" && [ ! -e "$T" ] && [ ! -L "$T" ] || { echo "removing $T failed"; return 4; }
  fi
  CUR=$(objstate "$P")
  [ "$CUR" = "$PR" ] && return 0                                # never changed (interrupted before the change) or done
  case $KIND in                                                 # else it must be exactly what this run left there
    put)   [ "${CUR%:*:*}" = "$AF" ];;
    rm)    [ "$CUR" = absent ];;
    mkdir) [ "${CUR%%:*}" = dir ];;
    *)     false;; esac || { echo "$D is [$CUR]: neither the original [$PR] nor what this run left [$AF]; not overwritten"; return 4; }
  [ ! -e "$T" ] && [ ! -L "$T" ] || { echo "a stale $T exists"; return 4; }
  case $PR in
    absent) if [ "$KIND" = mkdir ]; then rmdir "$P" || { echo "rmdir $D failed (not empty?)"; return 4; }
            else rm -f "$P" || { echo "rm $D failed"; return 4; }; fi;;
    file:*) [ -f "$RUN/bk.$SEQ" ] && [ "$(sha "$RUN/bk.$SEQ")" = "$(cut -d: -f2 <<<"$PR")" ] || { echo "the backup of $D is absent or differs"; return 4; }
            cp --preserve=mode,ownership,timestamps "$RUN/bk.$SEQ" "$T" && sync "$T" && mv -T -f "$T" "$P" || { rm -f "$T"; echo "restoring $D failed"; return 4; };;
    link:*) txt=$(cut -d: -f2 <<<"$PR" | base64 -d) || { echo "link text of $D unreadable"; return 4; }
            ln -s -- "$txt" "$T" && mv -T -f "$T" "$P" || { rm -f "$T"; echo "restoring the link $D failed"; return 4; };;
    *) echo "unknown prior [$PR]"; return 4;; esac
  sync "$(dirname "$P")"
  [ "$(objstate "$P")" = "$PR" ] || { echo "$D after restore is [$(objstate "$P")], not [$PR]"; return 4; }
  return 0; }
mf_rollback(){ # GROUP: this group's entries, newest first, each verified; stops at the first mismatch
  local G=$1 SEQ g KIND D PR AF msg n=0 s p
  ORIGC=""   # the force state before this group's oldest open connector entry
  while IFS=$'\t' read -r s g KIND D p AF; do [ "$g" = "$G" ] && [ "$KIND" = conn ] || continue
    grep -q -x "$s" "$MFD" 2>/dev/null && continue; ORIGC=$p; break; done < "$MF"
  while IFS=$'\t' read -r SEQ g KIND D PR AF; do
    [ "$g" = "$G" ] || continue
    grep -q -x "$SEQ" "$MFD" 2>/dev/null && continue
    msg=$(restore_entry "$SEQ" "$KIND" "$D" "$PR" "$AF") || die 4 "STOP mf-rollback $G: entry $SEQ $D: $msg; later entries of $G stay as they are"
    printf '%s\n' "$SEQ" >> "$MFD" && sync "$MFD" || die 4 "STOP mf-rollback: cannot record entry $SEQ"
    log "mf-rollback $SEQ [$G] $KIND $D -> $PR"; n=$((n+1))
  done < <(tac "$MF")
  log "mf-rollback $G: $n entr$([ $n = 1 ] && echo y || echo ies) restored"; }
mf_open(){ local G=$1; awk -F'\t' -v g="$G" '$2==g{print $1}' "$MF" | while read -r s; do grep -q -x "$s" "$MFD" 2>/dev/null || echo "$s"; done; }

# ---- guest (F12) ----------------------------------------------------------------------------------------------------
G(){ timeout --foreground "${GT:-60}" ssh "${GOPT[@]}" "$GH" "$@" < /dev/null; }
gcap(){ # TAG CMD: one guest command; output in $RUN/g-TAG.out; rc = ssh's; a failed write is rc 3
  local T=$1; shift; local F="$K/g-$T.out" r w
  G "$*" > "$F" 2> "$K/g-$T.err"; r=$?
  [ -f "$F" ] || { log "g $T: no output file"; return 3; }
  printf '== %s g %s rc=%s %s\n' "$(ts)" "$T" "$r" "$*" >> "$K/guest-ops.log" && cat "$F" >> "$K/guest-ops.log" || { log "g $T: guest-ops.log write failed"; return 3; }
  return $r; }

# =====================================================================================================================
case $OP in
s0-pin104)
  [ -e "$K/104.pin" ] && die 3 "REFUSE s0-pin104: $K/104.pin exists; a new pin is a new admission"
  P=$(unitpid qdev-host-device@104-gpu0r) && [ -n "$P" ] && [ "$P" != 0 ] || die 4 "STOP s0-pin104: no MainPID"
  ID=$(ident "$P") || die 4 "STOP s0-pin104: pid $P gone"
  E=$(sha "$PROC/$P/exe") || die 4 "STOP s0-pin104: exe unreadable"
  [ "$E" = "$SMOKE20_QDEV_HOST_SHA" ] || die 4 "STOP s0-pin104: exe ${E:0:16} is not SMOKE-20's qdev/qdev-host ${SMOKE20_QDEV_HOST_SHA:0:16} (tar ${SMOKE20_TAR_SHA:0:16})"
  [ -s "$K/units-s0.txt" ] || die 3 "REFUSE s0-pin104: run s0-units first"
  needinv; L1=$(grep "^QDEV pid=$P " "$INVF")
  grep -q -E "^QDEV pid=$P start=[0-9]+ .* parse=ok kms=$EDP standby=1 control=$C104 " <<<"$L1" || die 4 "STOP s0-pin104: argv not [--kms $EDP, --kms-standby, --control $C104]: [$L1]"
  # R3-4: the live connect/disconnect callbacks are exactly the ones the operator read in S0 (arguments 1 and 2, "-" for
  # none), each is in 104's own unit definition, and none of their scripts can reach the panel protocol
  CB=$(sed 's/.* oncon=\([^ ]*\) ondis=\([^ ]*\) .*/\1 \2/' <<<"$L1"); i=0
  for w in "${1:?expected --on-connect value or -}" "${2:?expected --on-disconnect value or -}"; do i=$((i+1))
    got=$(cut -d' ' -f$i <<<"$CB"); [ "$got" = - ] && v=- || v=$(base64 -d <<<"$got") || die 4 "STOP s0-pin104: callback $i undecodable"
    [ "$v" = "$w" ] || die 4 "STOP s0-pin104: live callback $i is [$v], not the S0-read [$w]"
    [ "$v" = - ] && continue
    grep -q -F -- "$v" "$(R /etc/qdev-host/units/104-gpu0r.env)" "$K/units-s0.txt" 2>/dev/null \
      || die 4 "STOP s0-pin104: live callback $i [$v] is not in 104's unit definition (its env file or ExecStart)"
    f=$(R "${v%% *}"); [ -f "$f" ] && [ -r "$f" ] || die 4 "STOP s0-pin104: callback $i program ${v%% *} is not a readable file"
    ! grep -a -q -E 'panelctl|panel (take|release|status|switch|lease)|control\.sock|socat|qdev-host-select' "$f" \
      || die 4 "STOP s0-pin104: callback $i program ${v%% *} can reach the panel protocol"
  done
  [ "$(ident "$P")" = "$ID" ] || die 4 "STOP s0-pin104: 104 changed while it was read"
  dput "$K/104.pin" "$ID $E" && dput "$K/104.line" "$L1" || die 4 "STOP s0-pin104: cannot write the pin"
  log "s0-pin104: [$ID] exe $(readlink "$PROC/$P/exe") sha256 $E = SMOKE-20 member; callbacks [$1] [$2]; argv parsed: $L1";;
chk104) chk104; log "chk104: unchanged ($(cat "$K/104.pin"))";;
s0-pin102)  # the S0 102 server (SMOKE-22): its executable sha is what the client rollback requires back (R 6-7)
  # VM 102 at S0 is either stopped (stage "absent": no 102 server at all) or runs the receipted SMOKE-22 server
  [ -e "$K/s0-102-sha.txt" ] && die 3 "REFUSE s0-pin102: recorded already"
  QS=$(qmst) || die 4 "STOP s0-pin102: qm status 102 failed or is neither running nor stopped"
  P=$(unitpid qdev-host-device@102-gpu0r) || die 4 "STOP s0-pin102: the 102-gpu0r MainPID query failed"; needinv
  if [ "$QS" = stopped ]; then
    { [ -z "$P" ] || [ "$P" = 0 ]; } && ! grep -q -E "^QDEV .* control=$C102 " "$INVF" || die 4 "STOP s0-pin102: VM 102 is stopped but a 102 server runs (MainPID [$P])"
    E=absent; L1="VM 102 stopped, no 102 server"
  else
    [ -n "$P" ] && [ "$P" != 0 ] || die 4 "STOP s0-pin102: VM 102 runs without a 102-gpu0r MainPID"
    L1=$(grep "^QDEV pid=$P " "$INVF")
    grep -q -E "^QDEV pid=$P start=[0-9]+ .* parse=ok kms=[^-][^ ]* standby=1 control=$C102 " <<<"$L1" || die 4 "STOP s0-pin102: 102-gpu0r argv lacks --kms / --kms-standby / $C102: [$L1]"
    # R3-5: the S0 server is the receipted SMOKE-22 member, not merely whatever runs now
    E=$(sed 's/.* sha=\([0-9a-f]*\) .*/\1/' <<<"$L1"); [ "$E" = "$SMOKE22_QDEV_HOST_SHA" ] || die 4 "STOP s0-pin102: 102's executable ${E:0:16} is not SMOKE-22's qdev/qdev-host ${SMOKE22_QDEV_HOST_SHA:0:16}"
  fi
  # R3-8: no receiver runs before this run starts one
  settled $DISPU || die 4 "STOP s0-pin102: $DISPU is not proven settled (one read: [$UA/$USUB] MainPID [$UP] job [$UJ]); a receiver this run did not start"
  # R3-7: restart-102.sh, read in S0, recorded by its object; it must not reach the panel protocol or qdevctl
  RS=$(R /root/uvg/restart-102.sh); RH=$(sha "$RS") || die 4 "STOP s0-pin102: $RS unreadable"
  ! grep -a -q -e panelctl -e qdevctl -e 'panel ' "$RS" \
    || die 4 "STOP s0-pin102: $RS calls a panel client or qdevctl: [$(grep -a -n -e panelctl -e qdevctl -e 'panel ' "$RS" | head -3 | paste -sd'|')]"
  dput "$K/s0-102-sha.txt" "$E" && dput "$K/102.stage" "$E" && dput "$K/restart102.sha" "$RH" || die 4 "STOP s0-pin102: write"
  log "s0-pin102: $L1; restart-102.sh ${RH:0:16}";;
s0-units) [ -e "$K/units-s0.txt" ] && die 3 "REFUSE: units-s0.txt exists"
  units_now > "$K/units-s0.txt" || die 4 "STOP s0-units: systemctl show failed"; log "s0-units: recorded $(sha "$K/units-s0.txt" | cut -c1-16)";;
chk-units) chk_units; log "chk-units: unchanged";;
seat-pin)
  oplock; [ -e "$K/seat.pin" ] && die 3 "REFUSE seat-pin: a pin exists"
  S=$(seat_ident) || die 4 "STOP seat-pin: the running v-aux-seat is not identified as the reviewed source ${SEAT_SRC_SHA:0:16} run by bash from its fd 255 (its definition is in units-s0.txt)"
  [ "$(awk '{print $5}' <<<"$S")" = /etc/v-aux/seat.conf ] || die 4 "STOP seat-pin: its effective conf is $(awk '{print $5}' <<<"$S"), not /etc/v-aux/seat.conf (outside consent G2b)"
  dput "$K/seat.pin" "$S" || die 4 "STOP seat-pin: write"; log "seat-pin: [$S]: conf() re-reads /etc/v-aux/seat.conf at every next/prev (reviewed source)";;
seat-chk) seat_chk; log "seat-chk: daemon unchanged$([ -e "$K/seat.held" ] && echo '; hold in place')";;
pin-client)
  oplock; PP=${1:?path}; PS=${2:?sha}; M=new; [ "${3:-}" = pre ] && M=pre
  [ "$(sha "$PP")" = "$PS" ] || die 4 "STOP pin-client: $PP is $(sha "$PP"), not $PS"
  w1=$(grep -a -c 'waiting: ' "$PP"); w2=$(grep -a -c 'cannot be probed' "$PP")
  [ $M = pre ] || { [ "$w1" -gt 0 ] && [ "$w2" -gt 0 ]; } || die 4 "STOP pin-client: witnesses waiting=$w1 cannot-be-probed=$w2"
  dput "$K/panelctl.pin" "$PP $PS $M" || die 4 "STOP pin-client: write"; log "pin-client: $PP $PS ($M; waiting=$w1 cannot-be-probed=$w2)";;
inventory) inventory; r=$?; cat "$INVF"; log "inventory -> $INVF rc=$r"; exit $([ $r = 0 ] && echo 0 || echo 4);;
state) oplock; state "${1:?EXP}" "${2:-}" || exit 4;;
drain) oplock; chk104; seat_chk; drain; log "drain: no client in flight";;
holders)
  T=${1:?tag}; F="$K/holders-$T.txt"; [ -e "$F" ] && die 3 "REFUSE holders: $F exists"; RUN=$K
  inv holders > "$F"; r=$?
  [ $r = 0 ] && [ "$(tail -n 1 "$F")" = "END rc=0" ] || die 4 "STOP holders $T: inventory rc=$r, last line [$(tail -n 1 "$F")]: $(grep '^UNINSPECTABLE' "$F" | paste -sd';')"
  idof(){ local p; p=$(unitpid "$1") && [ -n "$p" ] && [ "$p" != 0 ] && ident "$p" | awk '{print $2" "$3}'; }
  A102=$(idof qdev-host-device@102-gpu0r); A104=$(awk '{print $2" "$3}' "$K/104.pin"); AD=$(dispid)   # only the run's own receiver
  if [ "$T" = s0 ]; then grep '^HOLD .* class=card2 ' "$F" | sed 's/^HOLD pid=\([0-9]*\) start=\([0-9]*\) .*/\1 \2/' | sort -u > "$RUN/card2-baseline.txt"
    log "holders s0: card2 baseline [$(paste -sd';' "$RUN/card2-baseline.txt")]"; exit 0; fi
  BAD=""
  while read -r p s; do id="$p $s"
    [ "$id" = "$A104" ] || [ "$id" = "${A102:-x}" ] || [ "$id" = "${AD:-x}" ] || grep -q -x "$id" "$RUN/card2-baseline.txt" || BAD+="card2:$id; "
  done < <(grep '^HOLD .* class=card2 ' "$F" | sed 's/^HOLD pid=\([0-9]*\) start=\([0-9]*\) .*/\1 \2/' | sort -u)
  if [ -n "$AD" ]; then  # the receiver's slot memfds and dma-bufs, by object identity, accumulated over the run
    grep "^HOLD pid=${AD% *} start=${AD#* } .* class=\(memfd\|dmabuf\) " "$F" | sed 's/.* obj=\([^ ]*\) .*/\1/' >> "$RUN/slot-objs.txt"; sort -u -o "$RUN/slot-objs.txt" "$RUN/slot-objs.txt"; fi
  if [ -s "$RUN/slot-objs.txt" ]; then
    while read -r p s o; do id="$p $s"; grep -q -x "$o" "$RUN/slot-objs.txt" || continue
      [ "$id" = "${AD:-x}" ] || [ "$id" = "${A102:-x}" ] || BAD+="slot $o:$id; "
    done < <(grep -E '^HOLD .* class=(memfd|dmabuf) ' "$F" | sed 's/^HOLD pid=\([0-9]*\) start=\([0-9]*\) .* obj=\([^ ]*\) .*/\1 \2 \3/'); fi
  [ -z "$BAD" ] || die 4 "STOP holders $T: unexpected holders: $BAD(allowed: 104 [$A104], 102-gpu0r [$A102], $DISPU [$AD], S0 card2 baseline)"
  log "holders $T: card2 and slot objects held only by 104 [$A104], 102-gpu0r [$A102], $DISPU [${AD:-none}] and the S0 baseline";;
disp-args)
  P=$(unitpid $DISPU) && [ -n "$P" ] && [ "$P" != 0 ] || die 4 "STOP disp-args: $DISPU has no MainPID"
  # R3-8: the receiver this run started (fresh identity) running the G3 qdev-disp member
  ID=$(ident "$P" | awk '{print $2" "$3}'); [ -n "$ID" ] && [ "$ID" = "$(dispid)" ] || die 4 "STOP disp-args: MainPID [$ID] is not the receiver this run started [$(dispid)]"
  [ "$(sha "$PROC/$P/exe")" = "$(cat "$K/disp.sha" 2>/dev/null)" ] || die 4 "STOP disp-args: the receiver's executable is not the G3 qdev-disp"
  mapfile -d '' -t A < "$PROC/$P/cmdline" || die 4 "STOP disp-args: cmdline"
  W="--vmid 102 --connector HDMI-A-1 --card card2 --slot 1 --control $C102 --display-socket /run/qdev-host/102-gpu0r/display1.sock"
  [ "${A[*]:1}" = "$W" ] || die 4 "STOP disp-args: argv [${A[*]:1}] is not exactly [$W]"
  log "disp-args: --control and --display-socket both name /run/qdev-host/102-gpu0r (one lessor/producer)";;
lock-take)
  oplock; exec 9>>"$LOCK" && flock -n 9 || die 3 "REFUSE the stand flock $LOCK is busy"
  S=$(cat "$LSTATE" 2>/dev/null); [ "$S" = released ] || die 3 "REFUSE lock.state='$S' (not released)"
  C="$(date -u +%Y%m%dT%H%M%SZ)-$$"
  # the claim is written while this op holds the flock; the claim id ties lock.owner to this K
  dput "$K/lock.claim" "$C" && dput "$LOWNER" "$LANE $C" && dput "$LSTATE" held || die 4 "STOP lock-take: writing the claim failed (lock.state [$(cat "$LSTATE" 2>/dev/null)])"
  claimed || die 4 "STOP lock-take: the claim does not read back"
  printf '%s %s: %s; claim %s (lock.state=held, lock.owner); each %s op holds the flock on %s while it runs\n' "$(date -u +%FT%TZ)" "$LANE" "${1:-VM 102 L125 HDMI display-1}" "$C" "$LANE" "$LOCK" >> "$L/STAND-STATE.txt" \
    || die 4 "STOP lock-take: STAND-STATE.txt write failed"
  log "lock-take: claim $C, lock.state=held";;
lock-release)
  oplock; [ -e "$LATCH" ] && die 4 "REFUSE lock-release: $LATCH exists; the stand stays claimed until the state is resolved"
  exec 9>>"$LOCK" && flock -n 9 || die 4 "STOP lock-release: the stand flock is busy (a client this lane started is still running, or another lane); the claim stays"
  claimed || die 4 "STOP lock-release: the claim is not this lane's (lock.state [$(cat "$LSTATE" 2>/dev/null)], lock.owner [$(cat "$LOWNER" 2>/dev/null)]); nothing changed"
  dput "$LSTATE" released && rm -f "$LOWNER" "$K/lock.claim" && [ ! -e "$LOWNER" ] || die 4 "STOP lock-release: writing the release failed"
  printf '%s %s: %s Claim released (flock free).\n' "$(date -u +%FT%TZ)" "$LANE" "${1:-VM 102 L125 done.}" >> "$L/STAND-STATE.txt" || die 4 "STOP lock-release: STAND-STATE.txt write failed"
  log "lock-release: flock free; lock.state=released";;
run-new)
  oplock; standlock; nolatch
  if [ -n "$RUN" ] && [ -f "$MF" ]; then O=$(for g in units conn client seat; do mf_open $g; done | paste -sd' ')
    [ -z "$O" ] || die 3 "REFUSE run-new: $RUN has entries not rolled back: [$O]"; fi
  N="$K/runs/$(date -u +%Y%m%dT%H%M%SZ)-$$"; mkdir -p "$K/runs" && mkdir "$N" && : > "$N/manifest" && dput "$K/current-run" "$N" || die 4 "STOP run-new"
  log "run-new: $N";;
mf-put) mutate; needrun; mf_put "${1:?group}" "${2:?src}" "${3:?dest}" "${4:?mode}" "${5:-}";;
mf-rm) mutate; needrun; mf_rm "${1:?group}" "${2:?dest}";;
mf-mkdir) mutate; needrun; mf_mkdir "${1:?group}" "${2:?dir}";;
mf-conn) mutate; needrun; mf_conn "${1:?group}" "${2:?off|detect}";;
mf-rollback)
  G=${1:?group}; oplock; standlock; nolatch; chk104; needrun
  case $G in
    client) # R3-5: a complete inventory in which EVERY panel server is the pinned 104 or the receipted SMOKE-22 102
            needinv; B104=$(cat "$K/104.line" 2>/dev/null) || die 4 "STOP: no 104 line"
            BAD=$(grep '^QDEV .* kms=[^-]' "$INVF" | while read -r l; do
                    [ "$l" = "$B104" ] && continue
                    grep -q -E "^QDEV .* sha=$SMOKE22_QDEV_HOST_SHA parse=ok kms=[^-][^ ]* standby=1 control=$C102 " <<<"$l" && continue
                    echo "$l"; done)
            [ -z "$BAD" ] && [ "$(grep -c "^QDEV .* sha=$SMOKE22_QDEV_HOST_SHA .* control=$C102 " "$INVF")" -le 1 ] \
              || die 4 "STOP mf-rollback client: a server that is neither pinned 104 nor the SMOKE-22 102 remains ([$(paste -sd';' <<<"$BAD")]); keep the new client and the hold";;
    seat)   [ -z "$(mf_open client)" ] || die 4 "STOP mf-rollback seat: the client group is not restored yet";;
  esac
  mf_rollback "$G"
  [ "$G" = seat ] && { rm -f "$K/seat.held"; seat_chk; [ ! -e "$(R /etc/v-aux/seat.conf)" ] || die 4 "STOP seat release: seat.conf still exists"; log "seat released: v-aux-seat back to its PATH qdev-panelctl"; }
  exit 0;;
mf-show) needrun; cat "$MF"; echo "done: $(paste -sd' ' "$MFD" 2>/dev/null)"; for g in units conn client seat; do echo "open $g: $(mf_open $g | paste -sd' ')"; done;;
mk-disp-unit)
  P=${1:?pkgdir}; needrun; T="$P/qdev/units/qdev-host-disp@.service"; O="$RUN/qdev-host-disp@102-disp1.service"
  # R4-F4: this disposable instance never restarts itself: the run's pinned process is the only receiver it can have
  W=$(disp_unit_compute "$T" "$O" "$P") || die 3 "REFUSE mk-disp-unit: $W"
  log "mk-disp-unit: $O (the template with ExecStart=$P/qdev/qdev-disp and Restart=no; an instance file, the global template untouched)";;
mk-gpu0r-dropin)
  P=${1:?pkgdir}; needrun; S="$(R /etc/systemd/system/qdev-host-device@102-gpu0r.service.d)/62-l125-vm102-smoke22.conf"; O="$RUN/63-l125-vm102-displays.conf"
  # R7: only the one non-comment ExecStart=<command> line is matched and edited (the live 62 file names --kms-standby
  # in a comment too); the refusal reasons are the same in the S0 precheck
  W=$(dropin_compute "$S" "$O" "$P") || die 3 "REFUSE mk-gpu0r-dropin: $W"
  diff "$S" "$O" > "$RUN/dropin.diff"; [ $? = 1 ] || die 3 "REFUSE mk-gpu0r-dropin: diff failed or nothing changed"
  log "mk-gpu0r-dropin: $O; diff in $RUN/dropin.diff ($(grep -c '^[<>]' "$RUN/dropin.diff") lines)";;
stage)  # TAR SHA SUMS MEMBER=SHA...: the G3 package under /opt/uniq-vgpu, only after every check passed (F12)
  mutate; T=${1:?tar}; SHA=${2:?sha}; SUMS=${3:?inner sums file}; shift 3
  # R3-10: exactly the five G3 receipt members, each once, each with a 64-hex hash
  G3M="qdev/plugins/uniq-vgpu.so qdev/qdev-disp qdev/qdev-host qdev/qdev-panelctl qdev/units/qdev-host-disp@.service"
  [ "$(printf '%s\n' "$@" | sed 's/=.*//' | sort | paste -sd' ')" = "$G3M" ] || die 2 "stage: the member set [$(printf '%s\n' "$@" | sed 's/=.*//' | sort | paste -sd' ')] is not exactly [$G3M]"
  for m in "$@"; do [[ ${m#*=} =~ ^[0-9a-f]{64}$ ]] || die 2 "stage: [$m] has no 64-hex hash"; done
  N=$(basename "$T" .tar.zst); D="$(R /opt/uniq-vgpu)/$N"; X="$(R /opt/uniq-vgpu)/.l125-stage-$$"
  [ "$(sha "$T")" = "$SHA" ] || die 3 "REFUSE stage: $T is not $SHA"
  [ ! -e "$X" ] || die 3 "REFUSE stage: $X exists"
  # R7: a package this controller placed in an earlier attempt is reused only when it is exactly the tar (entries, inner
  # sums, the five member hashes); anything else at $D is a refusal, never repaired
  if [ -e "$D" ] || [ -L "$D" ]; then W=$(stage_verify "$D" "$T" "$SUMS" "$@") || die 3 "REFUSE stage: $D exists and is not exactly the tar: $W"
    log "stage: $D exists and is exactly $T ($SHA): entries, $SUMS and the $# receipt member hashes verified; reused"; exit 0; fi
  mkdir "$X" || die 4 "STOP stage: mkdir $X"
  tar --zstd -xf "$T" -C "$X"; r=$?; [ $r = 0 ] || die 4 "STOP stage: tar rc=$r; $X left for inspection (not removed)"
  [ "$(ls -A "$X")" = "$N" ] && [ -d "$X/$N" ] || die 4 "STOP stage: the tar does not hold exactly $N/; $X left"
  ( cd "$X/$N" && sha256sum -c --quiet "$SUMS" ) > "$K/stage-sums.txt" 2>&1; r=$?
  [ $r = 0 ] || die 4 "STOP stage: $SUMS check rc=$r ($(head -3 "$K/stage-sums.txt" | paste -sd'|')); $X left"
  for m in "$@"; do f=${m%%=*}; h=${m#*=}
    [ "$(sha "$X/$N/$f")" = "$h" ] || die 4 "STOP stage: $f is $(sha "$X/$N/$f" | cut -c1-16), not the G3 receipt's ${h:0:16}; $X left"; done
  mv -T "$X/$N" "$D" && rmdir "$X" || die 4 "STOP stage: placing $D failed"
  log "stage: $T ($SHA) -> $D; $SUMS and the $# receipt member hashes verified";;
precheck) # TAR SHA SUMS MEMBER=SHA... (R7, S0, read-only): every S1/S3 parse/compute step and every S3 path
  # precondition, dry-run against the LIVE host files, before any mutation; writes only under $K/precheck
  # it runs in S0, before the claim: it reads, and writes only its own new directory under $K
  T=${1:?tar}; SHA=${2:?sha}; SUMS=${3:?inner sums file}; shift 3; mkdir -p "$K" || die 3 "precheck: mkdir $K"
  N=$(basename "$T" .tar.zst); P="/opt/uniq-vgpu/$N"; D="$K/precheck-$(date -u +%Y%m%dT%H%M%SZ)-$$"; F=""; mkdir "$D" || die 3 "precheck: mkdir $D"
  pf(){ F+="$*; "; }
  [ "$(sha "$T")" = "$SHA" ] || pf "the tar is not $SHA"
  # S1 stage: absent, or exactly the tar (an earlier attempt's placement)
  if [ -e "$(R "$P")" ] || [ -L "$(R "$P")" ]; then W=$(stage_verify "$(R "$P")" "$T" "$SUMS" "$@") && log "precheck: $P exists and is exactly the tar (stage will reuse it)" || pf "stage: $W"; fi
  [ -d "$(R /opt/uniq-vgpu)" ] || pf "/opt/uniq-vgpu does not exist"
  # S3 mk-disp-unit, from the tar's own template member (the file stage would place)
  bounded 120 tar --zstd -xOf "$T" "$N/qdev/units/qdev-host-disp@.service" > "$D/disp-template" 2>/dev/null || pf "the tar has no qdev/units/qdev-host-disp@.service"
  for m in "$@"; do [ "${m%%=*}" = qdev/units/qdev-host-disp@.service ] && { [ "$(sha "$D/disp-template")" = "${m#*=}" ] || pf "the template member is not ${m#*=}"; }; done
  W=$(disp_unit_compute "$D/disp-template" "$D/qdev-host-disp@102-disp1.service" "$P") || pf "mk-disp-unit: $W"
  # S1 (the staged qdev-host) and S3.2 (pin-client on the new client): both witness strings in both members
  for f in qdev/qdev-host qdev/qdev-panelctl; do
    bounded 120 tar --zstd -xOf "$T" "$N/$f" > "$D/member" 2>/dev/null || pf "the tar has no $f"
    for w in 'waiting: ' 'cannot be probed'; do [ "$(grep -a -c -- "$w" "$D/member")" -gt 0 ] || pf "$f has no witness [$w] (pin-client would STOP)"; done; done
  rm -f "$D/member"
  # S3 mk-gpu0r-dropin, on the live 62 file
  W=$(dropin_compute "$(R /etc/systemd/system/qdev-host-device@102-gpu0r.service.d)/62-l125-vm102-smoke22.conf" "$D/63-l125-vm102-displays.conf" "$P") \
    && diff "$(R /etc/systemd/system/qdev-host-device@102-gpu0r.service.d)/62-l125-vm102-smoke22.conf" "$D/63-l125-vm102-displays.conf" > "$D/dropin.diff"
  [ -s "$D/dropin.diff" ] || pf "mk-gpu0r-dropin: ${W:-no difference}"
  # S3 (and seat-hold) path preconditions, as mf_put / mf_rm / mf_mkdir check them
  for d in /etc/systemd/system/qdev-host-disp@102-disp1.service /etc/qdev-host/units/disp/102-disp1.env /run/qdev-host/102-gpu0r-display.env \
           /etc/systemd/system/qdev-host-device@102-gpu0r.service.d/63-l125-vm102-displays.conf \
           /etc/systemd/system/qdev-host-device@102-gpu0r.service.d/90-l125-display-env.conf \
           /etc/systemd/system/qdev-host-device@102-gpu0r.service.d/64-l117-isolation.conf /etc/v-aux/seat.conf /etc/v-aux /etc/qdev-host/units/disp; do
    allowed "$d" || pf "$d is not admitted"; s=$(objstate "$(R "$d")")
    case $d:$s in */v-aux:dir:*|*/units/disp:dir:*|*:absent) ;; *) pf "$d is $s, not absent";; esac   # the two dirs are made only when absent
    for x in .l125fwd .l125rev; do [ ! -e "$(R "$d")$x" ] && [ ! -L "$(R "$d")$x" ] || pf "a stale $d$x exists"; done; done
  for d in /etc/systemd/system /etc/qdev-host/units /run/qdev-host /etc/systemd/system/qdev-host-device@102-gpu0r.service.d /etc; do
    [ -d "$(R "$d")" ] || pf "the parent $d does not exist"; done
  s=$(objstate "$(R /etc/systemd/system/qdev-host-device@102-gpu0r.service.d/62-l125-vm102-smoke22.conf)"); case $s in file:*) ;; *) pf "62 is $s (mf-rm needs a file)";; esac
  c=$(objstate "$(R /usr/local/bin/qdev-panelctl)"); case $c in file:*|link:*) ;; *) pf "the client is $c (mf-put replace needs a file or link)";; esac
  for x in .l125fwd .l125rev; do [ ! -e "$(R /usr/local/bin/qdev-panelctl)$x" ] && [ ! -L "$(R /usr/local/bin/qdev-panelctl)$x" ] || pf "a stale client$x exists"; done
  { echo "client: $c"; echo "62: $s"; } > "$D/objects.txt"
  [ -z "$F" ] || die 3 "PRECHECK FAIL (nothing changed; computed files in $D): $F"
  log "precheck: PASS ($D): stage, mk-disp-unit, mk-gpu0r-dropin ($(grep -c '^[<>]' "$D/dropin.diff") diff lines) and every S3 path precondition computed on the live files; client $c";;
seat-hold)
  mutate; needrun; seat_chk; [ -e "$K/seat.held" ] && die 3 "REFUSE seat-hold: already held"
  printf '%s\n' "$SEATLINE" > "$RUN/seat.conf" || die 3 "write"
  [ -d "$(R /etc/v-aux)" ] || mf_mkdir seat /etc/v-aux
  mf_put seat "$RUN/seat.conf" /etc/v-aux/seat.conf 644
  dput "$K/seat.held" held || die 4 "STOP seat-hold: marker"
  seat_chk; log "seat-hold: the pinned daemon [$(cat "$K/seat.pin")] reads /etc/v-aux/seat.conf at every next/prev: SWITCH_CMD is now the no-op";;
seat-release) die 2 "seat-release is mf-rollback seat (after mf-rollback client)";;
daemon-reload) mutate
  bounded 60 systemctl daemon-reload || die 4 "STOP daemon-reload rc=$?"
  N=$(bounded 10 systemctl show -p NeedDaemonReload --value qdev-host-device@102-gpu0r) || die 4 "STOP daemon-reload: show"
  [ "$N" = no ] || die 4 "STOP daemon-reload: NeedDaemonReload=$N"; log "daemon-reload: ok";;
unit-start)  # U G3_QDEV_DISP_SHA (R3-8, R6-F4): start only from settled; pin the new invocation's live process at once
  DL=$(( $(date +%s) + ${UNIT_S:-90} ))   # R5-F2: the op's budget from entry
  U=${1:?unit}; XS=${2:?the G3 qdev/qdev-disp sha256}; [ "$U" = $DISPU ] || die 3 "REFUSE: only $DISPU"; mutate
  [ -e "$K/disp.pin" ] || [ -e "$K/disp.intent" ] && die 3 "REFUSE unit-start: a receiver of this run is pinned or a start of this run is recorded already (unit-stop first)"
  settled "$U" || die 4 "STOP unit-start: $U is not proven settled before the start (one read: [$UA/$USUB] MainPID [$UP] job [$UJ]); not this run's"
  I0=$UI
  RP=$(bounded 10 systemctl show -p Restart --value "$U") || die 4 "STOP unit-start: the Restart= query failed"
  [ "$RP" = no ] || die 4 "STOP unit-start: $U has Restart=[$RP], not no (R4-F4)"
  state 104 || die 4 "STOP unit-start: state 104 is not KNOWN (R4-F3: the terminal owner check before the receiver starts)"
  # the start gets the budget minus PR s, kept for pinning what it started even when our client times out
  PR=12; SN=$(( DL - $(date +%s) - KG - PR )); [ "$SN" -gt 1 ] || die 4 "STOP unit-start: the budget left cannot cover the start and its pin; nothing submitted"
  [ "$SN" -lt 30 ] || SN=30
  dput "$K/disp.intent" "pre=$I0" || die 4 "STOP unit-start: cannot record the start intent; nothing submitted"
  bounded "$SN" systemctl start "$U"; r=$?
  # R6-F4: whatever the start's rc, a NEW invocation with a live MainPID is pinned before any status is returned, so
  # state's layout (§R1) and unit-stop (§R3) both know it as this run's receiver
  ushow "$U" || die 4 "STOP unit-start: start rc=$r and the state read failed; nothing pinned (unit-stop: not settled is a STOP)"
  NI=""; if [ -n "$UI" ] && [ "$UI" != "$I0" ] && [ "$UP" != 0 ]; then
    NI=$UI; NP=$UP; ID=$(ident "$NP" | awk '{print $2" "$3}')
    [ -n "$ID" ] && ushow "$U" && [ "$UI" = "$NI" ] && [ "$UP" = "$NP" ] \
      || die 4 "STOP unit-start: rc=$r; invocation $NI MainPID $NP could not be identified unchanged; nothing pinned"
    dput "$K/disp.pin" "$ID" && dput "$K/disp.sha" "$XS" && dput "$K/disp.intent" "pre=$I0 inv=$NI pin=$ID" || die 4 "STOP unit-start: cannot write the receiver pin"
  fi
  [ $r = 0 ] && [ "$UA" = active ] && [ -e "$K/disp.pin" ] \
    || die 4 "STOP unit-start $U: rc=$r, one read [$UA/$USUB] MainPID [$UP] job [$UJ] invocation [$UI]; pinned [$(dispid)] (§R1, then §R3 unit-stop)"
  P=${ID%% *}; E=$(sha "$PROC/$P/exe") || die 4 "STOP unit-start: the receiver's executable is unreadable (pinned as this run's; unit-stop stops it)"
  [ "$E" = "$XS" ] || die 4 "STOP unit-start: the receiver runs ${E:0:16}, not the G3 qdev-disp ${XS:0:16} (pinned as this run's; unit-stop stops it)"
  log "unit-start $U: [$ID] invocation $NI exe = G3 qdev-disp ${XS:0:16}";;
unit-stop)   # R6-F4: stop only the pinned receiver; settled (one read) is a no-op; anything else STOP, records kept
  DL=$(( $(date +%s) + ${UNIT_S:-90} ))   # R5-F2: the op's budget from entry
  U=${1:?unit}; [ "$U" = $DISPU ] || die 3 "REFUSE: only $DISPU"; mutate
  retire(){ local x; for x in disp.pin disp.intent; do [ -e "$K/$x" ] && { mv -f "$K/$x" "$K/$x.$1.$(date -u +%H%M%S)" || die 4 "STOP unit-stop: $x rename"; }; done; true; }
  ushow "$U" || die 4 "STOP unit-stop: the $U state read failed; nothing retired"
  if settled_now; then retire ended; log "unit-stop $U: settled (one read: $UA/$USUB, MainPID 0, no job): nothing to stop"; exit 0; fi
  [ -z "$UJ" ] || die 4 "STOP unit-stop: $U has job [$UJ] ($UA/$USUB MainPID $UP); pin and intent kept; not continued"
  [ "$UA" = active ] && [ "$UP" != 0 ] || die 4 "STOP unit-stop: $U is [$UA/$USUB] MainPID [$UP] (in transition or unknown); pin and intent kept; not stopped"
  ID=$(ident "$UP" | awk '{print $2" "$3}')
  [ -e "$K/disp.pin" ] && [ -n "$(dispid)" ] && [ "$ID" = "$(dispid)" ] \
    || die 4 "STOP unit-stop: $U MainPID [$ID] (invocation $UI) is not the pinned receiver [$(dispid)]; pin and intent kept; not stopped"
  bounded 30 systemctl stop "$U"; r=$?
  settled "$U" || die 4 "STOP unit-stop $U: rc=$r and not proven settled afterwards (one read: [$UA/$USUB] MainPID [$UP] job [$UJ])"
  retire stopped; log "unit-stop $U: pinned [$ID] stopped";;
panel)
  V=${1:?VMID}; case $V in 104) SRC=102;; 102) SRC=104;; *) die 2 "panel 104|102";; esac
  mutate; seat_chk; [ -e "$K/seat.held" ] || die 3 "REFUSE panel: the seat hold is not in place"
  read -r PP M <<<"$(pc)"; [ "$M" = new ] || die 3 "REFUSE panel: the pinned client is the pre-cutover one"
  drain
  state "$SRC" || die 3 "REFUSE panel: the source state ($SRC owner, terminal) is not KNOWN; nothing was sent"
  # F2: the latch exists, durably, before the first byte is sent; only a proven terminal result removes it
  latch "IN-FLIGHT switch $SRC -> $V by $PP (pid $$): until its real result, a KNOWN $V state and a fresh 104 check"
  [ -s "$LATCH" ] || die 4 "STOP panel: the latch is not durable; nothing was sent"
  # the client runs in the background so that an interruption is handled at once (bash defers a trap until a foreground
  # child ends); the client itself is left alone: its transition is in flight and its result unknown, hence the latch.
  # R3-2: it inherits fd 9, so the stand flock stays held until the client itself has ended, even if this op is gone
  bounded 300 "$PP" "${pcargs[@]}" --transition-timeout 60000 switch "$V" > "$K/switch.out" 2>&1 8>&- &
  SWP=$!
  trap 'latch "interrupted during switch $SRC -> $V (client pid $SWP left running: result unknown)"; log "STOP panel: interrupted; latch kept"; exit 4' INT TERM HUP
  wait $SWP; rc=$?
  log "panel switch $SRC -> $V rc=$rc [$(tail -1 "$K/switch.out")]"
  [ $rc = 0 ] || { latch "switch rc=$rc [$(tail -1 "$K/switch.out")]: result not proven terminal"; die 4 "STOP panel: rc=$rc; latch kept; determine the terminal state read-only (state 104 / state 102, both journals)"; }
  ok=1; for i in $(seq 10); do state "$V" > /dev/null && { ok=0; break; }; sleep 1; done
  [ $ok = 0 ] || { latch "switch rc=0 but state $V not KNOWN within 10 s"; die 4 "STOP panel: state $V not KNOWN; latch kept"; }
  chk104
  rm -f "$LATCH" && sync "$K" && [ ! -e "$LATCH" ] || die 4 "STOP panel: cannot clear the latch"
  trap - INT TERM HUP
  log "panel $V: KNOWN; latch cleared";;
stop-show) [ -e "$LATCH" ] && { cat "$LATCH"; exit 4; }; log "no latch"; exit 0;;
stop-clear)
  EXP=${1:?104|102}; WHY=${2:?reason}; oplock; [ -e "$LATCH" ] || die 3 "REFUSE stop-clear: no latch"
  grep -q '104 identity changed\|104: no pin' "$LATCH" && die 4 "REFUSE stop-clear: 104 changed; that needs a new admission, not a clear"
  drain; state "$EXP" || die 4 "REFUSE stop-clear: state $EXP is not KNOWN; the latch stays"
  mv -f "$LATCH" "$K/PANEL.STOP.cleared.$(date -u +%Y%m%dT%H%M%SZ)" && sync "$K" || die 4 "STOP stop-clear: rename"
  log "stop-clear: KNOWN $EXP after read-only resolution; reason: $WHY";;
restart)
  # R5-F2: the one budget starts at command entry, before the preflight's blocking queries
  T00=$(date +%s); DL=$((T00 + ${RESTART_S:-900}))
  EXE=${1:?expected 102 executable sha256}; mutate; seat_chk; [ -e "$K/seat.held" ] || die 3 "REFUSE restart: the seat hold is not in place"
  needrun; [ "$EXE" = absent ] && EXE=stopped   # s0-102-sha.txt says "absent" when VM 102 was stopped at S0
  [ "$EXE" = stopped ] || [[ $EXE =~ ^[0-9a-f]{64}$ ]] || die 2 "restart: EXPECT_EXE_SHA (64 hex) or 'stopped'/'absent'"
  # R3-7: restart-102.sh must still be the object S0 read and recorded
  RS=$(R /root/uvg/restart-102.sh); RSHA=$(cat "$K/restart102.sha" 2>/dev/null) || die 3 "REFUSE restart: restart-102.sh was not recorded in S0 (s0-pin102)"
  [ "$(sha "$RS")" = "$RSHA" ] || die 4 "STOP restart: $RS is not the S0-recorded object ${RSHA:0:16}; nothing stopped"
  # R4-F2: one budget for the whole op; every producer below (inventory, unit and qm queries, socat, the client,
  # journalctl, the shutdown, restart-102.sh, the final state) runs through bounded, which refuses at <= 1 s left
  left(){ echo $(( DL - $(date +%s) - KG )); }   # what a producer may still use (the kill reserve excluded)
  drain; state 104 || die 3 "REFUSE restart: state 104 is not KNOWN (102 must be standby or stopped; a 102 owner exit runs its built-in failover)"
  P0=$(unitpid qdev-host-device@102-gpu0r) || die 4 "STOP restart: the 102-gpu0r MainPID query failed; nothing stopped"
  OLD=none; [ "$P0" != 0 ] && { OLD=$(ident "$P0") || OLD=none; }
  ST0=$(qmst) || die 4 "STOP restart: qm status 102 failed or is neither running nor stopped; nothing stopped"
  Q0=$(qmpid) || die 4 "STOP restart: qm status 102 --verbose failed; nothing stopped"
  [ "$ST0" = stopped ] || [ -n "$Q0" ] || die 4 "STOP restart: the running VM 102 has no QEMU pid in qm status; nothing stopped"
  # the guard only observes and latches; a failed record ends it (exit 3), which gate() and endguard() see as a STOP
  : > "$RUN/guard.obs" || die 4 "STOP restart: guard.obs"
  # R6-F1: TERM only sets a flag; the guard then takes one more sample, records it, writes its own end record and
  # exits 0 - its deliberate-shutdown code; a failed record is exit 3; anything else is not a deliberate end
  rm -f -- "$RUN/guard.end"; [ ! -e "$RUN/guard.end" ] || die 4 "STOP restart: $RUN/guard.end cannot be cleared; nothing stopped"
  ( GSTOP=0; trap 'GSTOP=1' TERM
    while :; do o=$(cat "$OWNERF" 2>/dev/null) || o="<missing>"
      if [ "$o" != 104 ]; then printf '%s display-owner=[%s]\n' "$(ts)" "$o" >> "$RUN/guard.obs" || exit 3
        [ -e "$LATCH" ] || dput "$LATCH" "$(ts) restart guard: display-owner was [$o], not 104, during the 102 restart (observed only)" || exit 3; fi
      if [ $GSTOP = 1 ]; then printf '%s guard stopped on request; last sample [%s]\n' "$(ts)" "$o" > "$RUN/guard.end" || exit 3; exit 0; fi
      sleep 0.5; done ) 8>&- 9>&- &
  GPID=$!; GUARD_FAILED=0
  trap 'kill $GPID 2>/dev/null; wait $GPID 2>/dev/null; latch "restart interrupted"; log "STOP restart: interrupted"; exit 4' INT TERM HUP
  trap 'kill $GPID 2>/dev/null' EXIT   # no path leaves the guard running after this op
  # our own child, read in the real /proc: gone, or a zombie not yet reaped, both mean it ended by itself
  guard_alive(){ kill -0 $GPID 2>/dev/null && [ "$(sed 's/.*) \(.\) .*/\1/' /proc/$GPID/stat 2>/dev/null)" != Z ]; }
  endguard(){ # R6-F1: the reaped exit code decides: only 0 with the guard's own end record is its deliberate shutdown
    local o gr
    kill -TERM $GPID 2>/dev/null; wait $GPID; gr=$?; trap - INT TERM HUP EXIT
    if [ "$gr" != 0 ] || ! grep -q 'guard stopped on request' "$RUN/guard.end" 2>/dev/null; then GUARD_FAILED=1
      latch "restart guard reaped with exit $gr$([ "$gr" = 3 ] && echo ' (its record failed)') and end record [$(head -c 120 "$RUN/guard.end" 2>/dev/null)], not its deliberate shutdown (0 + end record): the owner during the restart is unknown"; fi
    o=$(cat "$OWNERF" 2>/dev/null) || o="<missing>"      # one more observation after the guard ended
    if [ "$o" != 104 ]; then printf '%s display-owner=[%s] (final)\n' "$(ts)" "$o" >> "$RUN/guard.obs" || latch "guard.obs write failed (final [$o])"
      [ -e "$LATCH" ] || latch "restart guard: display-owner was [$o], not 104, at the end of the 102 restart (observed only)"; fi; }
  fail(){ endguard; latch "restart: $*"; die 4 "STOP restart: $* (after $(( $(date +%s) - T00 )) s)"; }
  complete(){ # STAGE - R5-F1: the expected stage is set, the final state 104 runs while the guard is live, then the
    # latch, the guard's record and the guard's own liveness are checked (gate), and the guard is stopped last; any
    # failure goes through fail() (guard ended, latched)
    dput "$K/102.stage" "$1" || fail "writing 102.stage [$1] failed"
    [ "$(left)" -gt 1 ] || fail "the budget is spent before the final state 104"
    ( state 104 ) || fail "state 104 not KNOWN within the budget at the completion"
    gate "the end of the completion (after the final state 104)"
    endguard
    [ "$GUARD_FAILED" = 0 ] || die 4 "STOP restart: the guard was not reaped from its deliberate shutdown ($(head -1 "$LATCH" 2>/dev/null)); the owner during the restart is unknown"
    [ -s "$RUN/guard.obs" ] && { latch "restart: the guard observed a non-104 owner"; die 4 "STOP restart: display-owner left 104: $(paste -sd';' "$RUN/guard.obs"); no command was sent"; }
    [ -e "$LATCH" ] && die 4 "STOP restart: latched ($(head -1 "$LATCH"))"
    return 0; }
  reads(){ # the blocking re-reads before an action; gate() comes after them, the action right after gate()
    ( chk104 ) > /dev/null || fail "104 changed before $1"
    ( seat_chk ) > /dev/null || fail "the seat daemon or its hold changed before $1"
    ( chk_units ) > /dev/null || fail "the 103/104/v-aux-seat definition changed before $1"; }
  gate(){ # R4-F1: no blocking call in here (a flag file, our child's /proc entry, the owner record, the clock); sets GL
    local o; [ -e "$LATCH" ] && fail "latched before $1: $(head -1 "$LATCH")"
    guard_alive || fail "the guard ended before $1 (a failed record)"
    [ -f "$RUN/guard.obs" ] && [ ! -L "$RUN/guard.obs" ] || fail "the guard's record $RUN/guard.obs is not a regular file before $1 (the guard cannot record)"
    [ -s "$RUN/guard.obs" ] && fail "the guard observed a non-104 owner before $1: $(paste -sd';' "$RUN/guard.obs")"
    o=$(cat "$OWNERF" 2>/dev/null) || o="<missing>"; [ "$o" = 104 ] || fail "display-owner [$o] before $1"
    GL=$(left); [ "$GL" -gt 1 ] || fail "the ${RESTART_S:-900} s budget is spent before $1"; }
  t0=$(date -u '+%F %T')
  # S102 R2-F3 (REWORK 20261211T084601Z): one evidence identity per restart invocation, $RUN/restarts/$RID: the
  # shutdown and stop receipts of THIS restart and its stop record.  Its scope (R2 ALLOW_MERGE 093216Z condition 3):
  #   "not submitted"                       no qm stop was attempted by this restart
  #   "intent (pre-gate; ...)"              a pre-gate observation only: the expiry qualified and the stop's reads and
  #                                         gate came next; left alone (an interruption) it proves neither way
  #   "submitted: qm stop 102 rc=0"         the bounded client returned 0
  #   "attempted: bounded qm stop 102 rc=N (submission/outcome unverified)"   any nonzero wrapper exit: bounded may
  #                                         have refused before the client ran, or the cap ended it before PVE's
  #                                         outcome was known; nothing here establishes either
  # A run that restarts VM 102 several times (R5: the arms, then W7) keeps each restart's files apart
  RID="restart-$(date -u +%Y%m%dT%H%M%SZ)-$$"; RD="$RUN/restarts/$RID"
  mkdir -p -- "$RUN/restarts" && mkdir -- "$RD" && dput "$RD/stop" "not submitted" \
    || fail "capture setup: the restart evidence dir $RD cannot be created; nothing submitted to VM 102"
  # R2 condition 2: the progress lines below go through the guarded STOP path; log() alone exits on a failed append,
  # which would bypass fail() (guard end, PANEL.STOP) - e.g. right after qm stop returned
  plog(){ ( log "$@" ) || fail "$RID: the progress log $K/l125.log cannot be written [${1:0:100}]"; }
  if [ "$ST0" = running ]; then
    # S102 (L117 finding 2026-12-11): VM 102's macOS guest at the login window ignores the ACPI request (the 896 s
    # qm shutdown expired: PANEL.STOP with 102 running and 102.stage stale).  R2 (REWORK 20261211T084601Z F1, F2):
    #  * the graceful request gets at most ACPI_MAX s - 90 s is the maximum, the earlier VM 102 lanes' chain
    #    (l11b-kcab.sh: qm shutdown 102 --timeout 90) - less when the budget is short, never less than ACPI_MIN s, and
    #    its own outer cap of --timeout + ACPI_OVER s (W7 08:19:38Z: qm ended by itself, rc 255, < 2 s after its timeout)
    #  * after that cap REC_S stays for the recovery: the caps of every producer up to the verified exit of VM 102 -
    #    the post-request qm status 10; the reads: chk104 10+60, seat_chk 10+60, chk_units 3x20; qm stop STOP_S; one
    #    stopped status 10; one cleanup journal read 30; the old 102-gpu0r identity 60.  A budget that cannot hold
    #    ACPI_MIN + ACPI_OVER + REC_S is refused before anything is submitted (latched; 102.stage unchanged).  The
    #    reserve covers only those named producer caps: further polling of the stop and the cleanup, a new boot
    #    (restart-102.sh, the start and probe waits) and the final guarded state 104 consume the rest of the deadline
    #  * the receipt is opened before the gate.  Only two results go on: rc 0 (the existing guarded wait for the stop
    #    below), or PVE's qualified expiry - rc 255 and the receipt byte-identical to the saved line, newline included
    #    ("VM quit/powerdown failed - got timeout\n", the W7 receipt, 39 bytes; R2 condition 1: cmp, a read error or an
    #    extra line does not qualify) - with a fresh running status, the one trigger of qm stop, behind the same reads
    #    + gate and its own receipt.  Any other result (another rc or bytes, a request killed by its cap, a receipt or
    #    status that failed) latches with no qm stop.
    # The successful path - graceful, or the expiry and qm stop rc 0 - waits for the stop and the qmeventd cleanup and
    # goes on to complete().  Stage (R2 ruling F3): the start and stopped terminals use complete()'s stage write and
    # its guarded state 104.  A failure before that write latches and can leave the pre-restart 102.stage; a failure
    # in the completion checks after it can leave the new value with a STOP - recovery starts from the actual
    # 102.stage and a verified state, never from an assumed one.
    ACPI_MAX=90; ACPI_MIN=10; ACPI_OVER=10; STOP_S=80; ACPI_EXPIRY='VM quit/powerdown failed - got timeout'
    REC_S=$(( 10 + (10 + 60) + (10 + 60) + 3 * 20 + STOP_S + 10 + 30 + 60 ))
    [ -n "$ROOT" ] && [[ ${L125_TEST_REC_S:-} =~ ^[0-9]+$ ]] && REC_S=$L125_TEST_REC_S   # doubles only (a fake tree); "" ROOT on the laptop ignores it
    reads "the shutdown of VM 102"
    exec 6> "$RD/qm-shutdown.txt" || fail "$RID: capture setup: the receipt $RD/qm-shutdown.txt cannot be opened; nothing submitted to VM 102"
    gate "the shutdown of VM 102"
    AT=$(( GL - ACPI_OVER - REC_S )); [ "$AT" -le "$ACPI_MAX" ] || AT=$ACPI_MAX
    [ "$AT" -ge "$ACPI_MIN" ] || fail "$RID: insufficient budget: $GL s left cannot hold a graceful request of $ACPI_MIN s, its $ACPI_OVER s cap margin and the $REC_S s recovery reserve; nothing submitted to VM 102"
    TS1=$(date +%s); bounded $(( AT + ACPI_OVER )) qm shutdown 102 --timeout "$AT" 9>&- 8>&- >&6 2>&6 6>&-; r=$?; exec 6>&-
    plog "$RID: qm shutdown 102 --timeout $AT: rc=$r after $(( $(date +%s) - TS1 )) s [$(tail -1 "$RD/qm-shutdown.txt")] (its cap $(( AT + ACPI_OVER )) s; $GL s were left, recovery reserve $REC_S s)"
    if [ $r != 0 ]; then
      [ $r = 255 ] && printf '%s\n' "$ACPI_EXPIRY" | cmp -s - "$RD/qm-shutdown.txt" \
        || fail "$RID: qm shutdown 102 rc=$r [$(tail -1 "$RD/qm-shutdown.txt")] is not the qualified ACPI expiry (rc 255 and exactly the line [$ACPI_EXPIRY]); no qm stop submitted"
      S=$(qmst) || fail "$RID: qm status 102 failed after the ACPI expiry; no qm stop submitted"
      [ "$S" = running ] || fail "$RID: VM 102 is [$S] after the ACPI expiry, not running; no qm stop submitted"
      dput "$RD/stop" "intent (pre-gate; no submission recorded): qm stop 102 after the ACPI expiry" || fail "$RID: the stop record cannot be written; no qm stop submitted"
      plog "$RID: intent: qm stop 102 - the ACPI request expired (rc 255) with VM 102 running; its reads and gate come first ($(left) s left)"
      reads "the qm stop of VM 102"
      exec 6> "$RD/qm-stop.txt" || fail "$RID: capture setup: the receipt $RD/qm-stop.txt cannot be opened; no qm stop submitted"
      gate "the qm stop of VM 102"
      bounded "$STOP_S" qm stop 102 9>&- 8>&- >&6 2>&6 6>&-; r2=$?; exec 6>&-
      if [ $r2 = 0 ]; then
        dput "$RD/stop" "submitted: qm stop 102 rc=0" || fail "$RID: qm stop 102 returned rc=0 and its stop record cannot be written"
        plog "$RID: qm stop 102 submitted: rc=0 [$(tail -1 "$RD/qm-stop.txt")]"
      else   # R2 condition 3: bounded may have refused before the client ran, or its cap ended the client
        dput "$RD/stop" "attempted: bounded qm stop 102 rc=$r2 (submission/outcome unverified)" || fail "$RID: bounded qm stop 102 rc=$r2 and its stop record cannot be written"
        fail "$RID: bounded qm stop 102 rc=$r2: submission/outcome unverified; qm stop 102 rc=$r2 after qm shutdown 102 rc=$r (the ACPI expiry) [$(tail -1 "$RD/qm-stop.txt")]"
      fi
    fi
    while :; do S=$(qmst) || fail "qm status 102 failed while waiting for the stop"; [ "$S" = stopped ] && break
      gate "waiting for VM 102 to stop"; sleep 1; done
    # its qmeventd cleanup must be seen before anything starts again
    while :; do bounded 30 journalctl -q --since "$t0 UTC" --utc --no-pager > "$RUN/restart-journal.txt" 9>&- 8>&-; jr=$?
      [ $jr = 0 ] || fail "journalctl rc=$jr while waiting for the cleanup"
      grep -q 'Finished cleanup for 102' "$RUN/restart-journal.txt" && break; gate "waiting for the qmeventd cleanup of 102"; sleep 1; done
  fi
  if [ "$OLD" != none ]; then CUR=$(ident "$P0" 2>/dev/null) || CUR=gone; [ "$CUR" != "$OLD" ] || fail "the old 102-gpu0r [$OLD] is still alive"; fi
  if [ "$EXE" = stopped ]; then   # the revert to an S0 state in which 102 was stopped
    p=$(unitpid qdev-host-device@102-gpu0r) || fail "the 102-gpu0r MainPID query failed"; [ "$p" = 0 ] || fail "a 102-gpu0r runs although VM 102 is stopped"
    complete absent
    log "restart stopped: VM 102 stopped in $(( $(date +%s) - T00 )) s; 102-gpu0r [$OLD] gone; final state 104 KNOWN with the guard live; guard observed nothing; $RID stop record [$(cat "$RD/stop")]"; exit 0; fi
  reads "restart-102.sh"
  [ "$(sha "$RS")" = "$RSHA" ] || fail "restart-102.sh changed since S0"
  gate "restart-102.sh"
  bounded "$GL" bash "$RS" < /dev/null > "$RUN/restart-out.txt" 2>&1 9>&- 8>&-; RR=$?
  sed 's/^/restart-102.sh: /' "$RUN/restart-out.txt" | cut -c1-260 >> "$K/l125.log" || fail "l125.log write"
  [ $RR = 0 ] || fail "restart-102.sh rc=$RR"
  while :; do S=$(qmst) || fail "qm status 102 failed while waiting for the start"
    A1=$(unitstate qdev-host-device@102-gpu0r) && A2=$(unitstate qdev-host-device@102-tp0) || fail "the 102 unit state query failed"
    [ "$S" = running ] && [ "$A1 $A2" = "active active" ] && break
    gate "waiting for VM 102 and its units ($S, $A1 $A2)"; sleep 1; done
  Q1=$(qmpid) || fail "qm status 102 --verbose failed"; [ -n "$Q1" ] && [ "$Q1" != "$Q0" ] || fail "no new QEMU process for VM 102 (pid [$Q0] -> [$Q1])"
  P1=$(unitpid qdev-host-device@102-gpu0r) && [ "$P1" != 0 ] || fail "the new 102-gpu0r MainPID query failed or is 0"
  NEW=$(ident "$P1") || fail "new 102-gpu0r gone"
  [ "$NEW" != "$OLD" ] || fail "102-gpu0r is the old process"
  [ "$(sha "$PROC/$P1/exe")" = "$EXE" ] || fail "the new 102-gpu0r executable is $(sha "$PROC/$P1/exe" | cut -c1-16), not ${EXE:0:16}"
  # R4-F3 (qdev-host ea1ad23, L124 D-KMS-OPEN-BEFORE-VFU R8): "standby" from panel status may come before the probe has
  # finished; only panel_probe_finish publishes the outcome.  Required: its completion record from this process (_PID
  # = the new MainPID, since t0, identity unchanged after) - "standby (--kms-standby): ..." - or its failure, a STOP
  PF='standby (--kms-standby): the panel stays with its owner until "panel take"'
  while :; do bounded 30 journalctl -q -o cat --since "$t0 UTC" --utc --no-pager _PID="$P1" > "$RUN/probe-journal.txt" 9>&- 8>&-; jr=$?
    [ $jr = 0 ] || fail "journalctl rc=$jr while waiting for 102's probe to finish"
    grep -q -F 'probe failed:' "$RUN/probe-journal.txt" && fail "102's --kms probe failed: $(grep -m1 -F 'probe failed:' "$RUN/probe-journal.txt" | cut -c1-200)"
    grep -q -F -- "$PF" "$RUN/probe-journal.txt" && break
    gate "waiting for 102's probe to finish"; sleep 1; done
  [ "$(ident "$P1")" = "$NEW" ] || fail "102-gpu0r changed while its probe finished"
  # (R5-F2: no separate status read here; the final state 104 below requires 102's checked "standby" answer)
  complete "$EXE"
  log "restart: done in $(( $(date +%s) - T00 )) s: 102-gpu0r [$OLD] -> [$NEW] exe ${EXE:0:16}; QEMU pid [$Q0] -> [$Q1]; probe finished standby; final state 104 KNOWN with the guard live; guard observed nothing; $RID stop record [$(cat "$RD/stop")]";;
g) needheld; T="x$(date -u +%H%M%S%N)"; gcap "$T" "$*"; r=$?; cat "$K/g-$T.out"; log "g rc=$r: $*"; exit $r;;
c1)
  needheld; WP=${1:?ports}; WO=${2:?objects}; WN=${3:?online}
  gcap dpc 'ioreg -l -w0' || die 3 "c1: ioreg rc=$? (collection failed)"
  V=$(grep -o '"DisplayPortCount" = [0-9]*' "$K/g-dpc.out" | awk '{print $3}' | sort -u | paste -sd,)
  NO=$(grep -c -E '^[ |]*\+-o AppleParavirtDisplay[@< ]' "$K/g-dpc.out")
  gcap spd 'system_profiler -json SPDisplaysDataType' || die 3 "c1: system_profiler rc=$? (collection failed)"
  # R3-9: a display counts as online only with spdisplays_online == spdisplays_yes; a missing or other value is unproven
  ON=$(python3 -I -c 'import json,sys
d=json.load(open(sys.argv[1])); n=0; unk=0
for g in d.get("SPDisplaysDataType",[]):
    for s in g.get("spdisplays_ndrvs",[]):
        v=s.get("spdisplays_online")
        if v=="spdisplays_yes": n+=1
        elif v!="spdisplays_no": unk+=1
if unk: print("unknown online value on %d display(s)" % unk); sys.exit(3)
print(n)' "$K/g-spd.out") || die 3 "c1: system_profiler output not parsable or online unproven [$ON]"
  log "c1: DisplayPortCount=[$V] display objects=$NO online=$ON (expected $WP/$WO/$WN)"
  [ "$V" = "$WP" ] && [ "$NO" = "$WO" ] && [ "$ON" = "$WN" ] || exit 4;;
guestlog)
  needheld; T=${1:?tag}; SE=${2:?since epoch}; BASE=${3:-}
  [ -z "$BASE" ] || [ -r "$K/g-log-$BASE.classes" ] || die 3 "guestlog $T: the baseline $BASE classes are missing or unreadable: no comparison"
  gcap "log-$T" "/usr/bin/log show --style compact --predicate 'messageType == error OR messageType == fault' --start \"\$(/bin/date -r $SE '+%Y-%m-%d %H:%M:%S')\"" \
    || die 3 "guestlog $T: rc=$? [$(head -c 300 "$K/g-log-$T.err")]: collection failed, not zero errors"
  head -1 "$K/g-log-$T.out" | grep -q '^Timestamp' || die 3 "guestlog $T: no log header: collection not proven"
  # R6-F6: a class is the whole message with every value kept (decimal and hex, any width, addresses included); only
  # the compact header's timestamp, type and [pid:tid] are removed.  There is no address template: the A/A of this
  # classifier on two captures of one tuple (d3080-limiter R1/R2) found no hex-bearing line at all.  A value that
  # differs makes a new class, and a new class is NONDECISIVE (rc 5), never a pass; every pipeline status is checked
  awk 'NR>1' "$K/g-log-$T.out" | sed -E 's/^[0-9-]+ [0-9:.+-]+ +[A-Za-z]+ +//; s/\[[0-9]+:[0-9a-fx]+\]//g' \
    | LC_ALL=C sort -u > "$K/g-log-$T.classes.tmp" && mv -f "$K/g-log-$T.classes.tmp" "$K/g-log-$T.classes" \
    || die 3 "guestlog $T: writing the classes failed"
  N=$(awk 'NR>1' "$K/g-log-$T.out" | wc -l) || die 3 "guestlog $T: count"
  if [ -n "$BASE" ]; then
    NEWC=$(LC_ALL=C comm -23 "$K/g-log-$T.classes" "$K/g-log-$BASE.classes") || die 3 "guestlog $T: the comparison with $BASE failed"
    printf '%s\n' "$NEWC" | sed '/^$/d' > "$K/g-log-$T.new" || die 3 "guestlog $T: writing the new classes failed"
    NN=$(wc -l < "$K/g-log-$T.new") || die 3 "guestlog $T: count"
    # R6-F6 (coordinator 12-09, the auditor's "new relevant host or guest error", ruling 073303Z): only new classes
    # from our graphics/display stack are judged; a class is relevant when this pattern matches anywhere in it
    # (process, subsystem or text, any case) - a wide match errs toward NONDECISIVE, never toward a pass
    RELRE='uniq-?vgpu|qdev|IOAccel|IOGPU|IOAF|Metal|AGX|AppleParavirt|WindowServer|SkyLight|CoreDisplay|QuartzCore|CoreAnimation|IOMFB|IOMobileFramebuffer|AppleDisplay|DisplayServices'
    grep -i -E -- "$RELRE" "$K/g-log-$T.new" > "$K/g-log-$T.new.rel"; r1=$?
    grep -v -i -E -- "$RELRE" "$K/g-log-$T.new" > "$K/g-log-$T.new.other"; r2=$?
    [ $r1 -le 1 ] && [ $r2 -le 1 ] || die 3 "guestlog $T: splitting the new classes failed (grep rc $r1/$r2): no result"
    NR=$(wc -l < "$K/g-log-$T.new.rel") && NO=$(wc -l < "$K/g-log-$T.new.other") || die 3 "guestlog $T: count"
    [ $(( NR + NO )) = "$NN" ] || die 3 "guestlog $T: the split ($NR + $NO) does not add up to $NN: no result"
    log "guestlog $T since $SE (guest-local start): $N lines, $(wc -l < "$K/g-log-$T.classes") classes, $NN not in $BASE: $NR of our graphics/display stack (g-log-$T.new.rel), $NO other (g-log-$T.new.other, reported, not judged)"
    [ "$NR" = 0 ] || { log "guestlog $T: NONDECISIVE: $NR new class(es) of our graphics/display stack (g-log-$T.new.rel); not certified, no pass"; exit 5; }
    log "guestlog $T: PASS: no new class of our graphics/display stack since $BASE (certified for that stack only)"
  else log "guestlog $T since $SE: $N lines, $(wc -l < "$K/g-log-$T.classes") classes (baseline)"; fi;;
ourlog)
  UU=${3:-qdev-host-device@102-gpu0r}; F="$K/journal-${2:?TAG}.txt"
  # -q: "no entries" is an empty file (a failed collection), never a one-line journal with zero errors
  journalctl -q -u "$UU" --since "${1:?since UTC}" --utc --no-pager -o short-iso-precise > "$F"; r=$?
  [ $r = 0 ] && [ -s "$F" ] && ! grep -q -x -- '-- No entries --' "$F" || die 3 "ourlog $2 $UU since $1: COLLECTION FAILED (journalctl rc=$r, $(wc -l < "$F") lines): not zero errors"
  E=$(grep -c 'ERROR' "$F"); LX=$(grep -c -e 'not acknowledged' -e 'still held' -e 'not observable' "$F")
  log "ourlog $2 $UU since $1: lines $(wc -l < "$F") error=$E lease-custody=$LX terminal=$(grep -c TERMINAL "$F") warn=$(grep -c WARN "$F")";;
shot)
  needheld; T=${1:?tag}; P=$(R "/var/lib/qdev-host/l125-$T.ppm")
  bounded 70 python3 -I "$(R /root/uvg/kdgate/kd-ctl-shot.py)" "$(R $C102)" "$P" > "$K/shot-$T.out" 2>&1; r1=$?
  bounded 120 python3 -I "$(R /root/uvg/kdgate/kd-ppm2png.py)" "$P" "$K/run-$T" >> "$K/shot-$T.out" 2>&1; r2=$?; rm -f "$P"
  log "shot $T: ctl rc=$r1 png rc=$r2 [$(tail -1 "$K/shot-$T.out")]"; [ $r1 = 0 ] && [ $r2 = 0 ] && [ -s "$K/run-$T-half.png" ] || exit 3;;
"") echo "usage: l125-stand.sh OP ... (see the header)"; exit 2;;
*) echo "unknown op $OP"; exit 2;;
esac
