#!/bin/bash
# No-VM test of the qdev-host reload guard (debt RELOAD-LIVE-REINIT): `reload` is refused while a
# vfio-user client (guest) is attached unless --allow-guest-gpu-loss is given, and a refused reload
# never reaches the plugin. Plugin: plugins/test-v2/test-v2-reload.so (test-v2 built as ABI 4 with
# a counting reload() and a backend_report() of "reloads=N"). The checks themselves run natively
# in tools/vfu-test-client (`ctl SOCK PREFIX CMD`, socket "-" = no client attached); this script
# only orchestrates.
#   tools/test-reload-guard.sh OUTDIR
# Env: QDEV_HOST (host binary, default ./qdev-host). Runs from the repo root after "make".
# QDEV_CL (the client, default ./tools/vfu-test-client); QDEV_EXEC (a runner both are started under, word-split:
# e.g. "qemu-aarch64 -L SYSROOT -E LD_LIBRARY_PATH=..." for an aarch64 build on an x86 host; default none).
# D-L165-RECOVERY-FLAG: a reload of a device whose backend reports device_available=0 is a recovery: under an
# attached guest it needs no --allow-guest-gpu-loss (the guest's GPU state is already lost, and the backend creates
# its successor fresh), the vCPU-stop requirement stays, and the reply says "(recovery)"; any other report (no token,
# a malformed one, one only inside a quoted value, no report) is refused as before (T2_AVAILABLE, see plugins/test-v2).
# r2: the gates (device_available, state_handover, handover_flush) read only the report's structured prefix, before
# path= and any quoted value, and a duplicated field counts as absent.
set -u
OUT=${1:?outdir}
HOST=${QDEV_HOST:-./qdev-host}
EXEC=${QDEV_EXEC:-}
CL="$EXEC ${QDEV_CL:-./tools/vfu-test-client}"
RUN=${RUN:-/tmp/qdev-rg-$$}      # short: unix socket paths are limited to 108 bytes
C=$RUN/ctl.sock
mkdir -p "$OUT" "$RUN"
rc=0
step() { echo "== $*" | tee -a "$OUT/summary.txt"; }
result() { local r=$1 what=$2; echo "   $what: $([ "$r" = 0 ] && echo PASS || echo "FAIL ($r)")" | tee -a "$OUT/summary.txt"; [ "$r" = 0 ] || rc=1; }
: > "$OUT/summary.txt"

timeout 60 $EXEC "$HOST" --plugin plugins/test-v2/test-v2-reload.so --socket "$RUN/dev.sock" --control "$C" -v \
    > "$OUT/host.log" 2>&1 &
PID=$!
for _ in $(seq 50); do [ -S "$RUN/dev.sock" ] && [ -S "$C" ] && break; sleep 0.1; done

step "no client attached yet: reload proceeds"
timeout 20 $CL - ctl "$C" "ok reloaded /x/backend-1.so" "reload /x/backend-1.so" \
    ctl "$C" "ok reloads=1" backend > "$OUT/detached-1.client.log" 2>&1
result $? "detached: reload proceeds and reaches the plugin (reloads=1)"

step "client attached: reload refused unless --allow-guest-gpu-loss"
timeout 30 $CL "$RUN/dev.sock" info dma \
    ctl "$C" "err reload refused: a vfio-user client (guest) is attached" "reload /x/backend-2.so" \
    ctl "$C" "err reload refused: a vfio-user client (guest) is attached" "reload /x/backend-2.so --reset" \
    ctl "$C" "ok reloads=1" backend \
    ctl "$C" "ok reloaded /x/backend-3.so (reset)" "reload /x/backend-3.so --reset --allow-guest-gpu-loss --vm-paused" \
    ctl "$C" "ok reloaded /x/backend-4.so" "reload --allow-guest-gpu-loss /x/backend-4.so --vm-paused" \
    ctl "$C" "ok reloads=3" backend \
    ctl "$C" "err usage: reload PATH" "reload /x/a.so /x/b.so" \
    ctl "$C" "err usage: reload PATH" "reload /x/a.so --bogus" \
    > "$OUT/attached.client.log" 2>&1
result $? "attached: 2 refusals never reach the plugin; --allow-guest-gpu-loss proceeds (2); bad arguments rejected"
grep -q "reload /x/backend-2.so refused: a vfio-user client (guest) is attached" "$OUT/host.log"
result $? "host log names the refusal reason"

step "client detached again: reload proceeds"
for _ in $(seq 50); do grep -q "client detached" "$OUT/host.log" && break; sleep 0.1; done
timeout 20 $CL - ctl "$C" "ok reloaded /x/backend-5.so" "reload /x/backend-5.so" \
    ctl "$C" "ok reloads=4" backend > "$OUT/detached-2.client.log" 2>&1
result $? "after the client detached: reload proceeds (reloads=4)"

kill -TERM "$PID" 2>/dev/null; wait "$PID" 2>/dev/null

# State hand-over reported by the backend (T2_HANDOVER, see plugins/test-v2): without the
# suspend-time flush a plain reload under an attached guest stays refused unless --allow-unflushed;
# with the flush it proceeds.
for mode in 1 2; do
  rm -f "$RUN/dev.sock" "$C"
  T2_HANDOVER=$mode timeout 60 $EXEC "$HOST" --plugin plugins/test-v2/test-v2-reload.so --socket "$RUN/dev.sock" --control "$C" -v \
      > "$OUT/host-handover$mode.log" 2>&1 &
  PID=$!
  for _ in $(seq 50); do [ -S "$RUN/dev.sock" ] && [ -S "$C" ] && break; sleep 0.1; done
  if [ $mode = 1 ]; then
    step "attached + hand-over WITHOUT flush: plain reload refused, --allow-unflushed proceeds"
    timeout 30 $CL "$RUN/dev.sock" info dma \
        ctl "$C" "err reload refused: a vfio-user client (guest) is attached; the backend state hand-over does not flush" "reload /x/h-1.so" \
        ctl "$C" "ok reloads=0" backend \
        ctl "$C" "ok reloaded /x/h-2.so" "reload /x/h-2.so --allow-unflushed --vm-paused" \
        ctl "$C" "ok reloads=1" backend \
        > "$OUT/handover1.client.log" 2>&1
    result $? "attached, unflushed hand-over: refused without the flag (never reaches the plugin), --allow-unflushed proceeds"
    grep -q "reload /x/h-1.so refused: a vfio-user client (guest) is attached and the backend hands the device state over without flushing" "$OUT/host-handover1.log"
    result $? "host log names the unflushed refusal reason"
  else
    step "attached + hand-over WITH flush: plain reload proceeds"
    timeout 30 $CL "$RUN/dev.sock" info dma \
        ctl "$C" "ok reloaded /x/h-3.so" "reload /x/h-3.so --vm-paused" \
        ctl "$C" "ok reloads=1" backend \
        > "$OUT/handover2.client.log" 2>&1
    result $? "attached, flushed hand-over: plain reload proceeds"
  fi
  kill -TERM "$PID" 2>/dev/null; wait "$PID" 2>/dev/null
done

# D-L165-RECOVERY-FLAG: the backend's availability (T2_AVAILABLE, see plugins/test-v2).  Each qdev-host gets its own
# run directory under $RUN (fresh sockets; the cleanup below removes them).
av_host() {   # av_host NAME MODE: one qdev-host with T2_AVAILABLE=MODE; sets PID, S (device socket), A (control)
  mkdir -p "$RUN/$1"
  S=$RUN/$1/dev.sock; A=$RUN/$1/ctl.sock
  T2_AVAILABLE=$2 timeout 120 $EXEC "$HOST" --plugin plugins/test-v2/test-v2-reload.so --socket "$S" --control "$A" -v \
      > "$OUT/host-$1.log" 2>&1 &
  PID=$!
  for _ in $(seq 100); do [ -S "$S" ] && [ -S "$A" ] && break; sleep 0.1; done
}
REIN="err reload refused: a vfio-user client (guest) is attached; an in-process reload leaves the guest GPU uninitialized"
av_host av1 1
step "recovery, no client attached: a failed reload leaves the device unavailable; its next reload is a recovery"
timeout 60 $CL - ctl "$A" "err reload: Input/output error" "reload /x/fail-0.so" \
    ctleq "$A" "ok reloaded /x/prev-0.so (recovery)" "reload /x/prev-0.so" \
    ctleq "$A" "ok reloaded /x/next-0.so" "reload /x/next-0.so" \
    ctl "$A" "ok reloads=3 " backend > "$OUT/recovery-detached.client.log" 2>&1
result $? "detached: the reload of the unavailable device says (recovery), the next one (available) does not"
step "recovery, client attached: the failed hand-over reload's plain rollback is admitted as a recovery"
timeout 90 $CL "$S" info dma \
    ctl "$A" "err reload: Input/output error" "reload /x/fail-1.so --vm-paused" \
    ctl "$A" "ok reloads=4 device_available=0 " backend \
    ctl "$A" "err reload refused: a vfio-user client (guest) is attached and its vCPUs are running" "reload /x/prev-1.so" \
    ctl "$A" "ok reloads=4 " backend \
    ctleq "$A" "ok reloaded /x/prev-1.so (recovery)" "reload /x/prev-1.so --vm-paused" \
    ctl "$A" "ok reloads=5 device_available=1 " backend \
    ctleq "$A" "ok reloaded /x/next-1.so" "reload /x/next-1.so --vm-paused" \
    ctl "$A" "err reload: Input/output error" "reload /x/fail-2.so --vm-paused" \
    ctleq "$A" "ok reloaded /x/prev-2.so (reset) (recovery)" "reload /x/prev-2.so --reset --vm-paused" \
    ctl "$A" "err reload: Input/output error" "reload /x/fail-3.so --vm-paused" \
    ctleq "$A" "ok reloaded /x/prev-3.so (recovery)" "reload /x/prev-3.so --allow-guest-gpu-loss --vm-paused" \
    ctl "$A" "$REIN" "reload /x/next-2.so --reset --vm-paused" \
    ctl "$A" "ok reloads=10 device_available=1 " backend \
    > "$OUT/recovery-attached.client.log" 2>&1
result $? "attached: a recovery needs no --allow-guest-gpu-loss but still the vCPU stop, says (recovery) (plain, --reset, with the flag); an available device's --reset reload stays refused"
n=$(grep -c "under an attached guest: recovery of an unavailable device (the backend reports device_available=0" "$OUT/host-av1.log")
[ "$n" = 4 ]
result $? "host log: one recovery line per admitted recovery under the guest, the vCPU-refused one included ($n, want 4)"
grep -q "reload /x/prev-1.so refused: a vfio-user client (guest) is attached and its vCPUs are running" "$OUT/host-av1.log"
result $? "host log: the recovery without a vCPU stop is refused by the vCPU-stop requirement"
kill -TERM "$PID" 2>/dev/null; wait "$PID" 2>/dev/null
# r2 (REWORK 20261220T004043Z): the gates read only the structured prefix (up to the first token that begins with
# path= or holds a quote), and a field counts only once; l/h/k: legacy reports holding the gate words in the unquoted
# path or a quoted value; d/e/H: duplicate structured fields (see plugins/test-v2).  Both requests carry --vm-paused,
# so only the consent guard stands before the plugin; reloads=0 proves the reload callback was never reached.
declare -A why=([q]="quoted token" [x]="malformed value" [p]="prefixed key" [n]="no report"
  [l]="legacy report, the path holds device_available=0" [d]="conflicting device_available=0 / =1"
  [e]="duplicate device_available=0" [h]="legacy report, the path holds state_handover=1 handover_flush=1"
  [H]="duplicate state_handover / handover_flush =0 then =1" [k]="no path=, the gate words only quoted")
for m in q x p n l d e h H k; do
  av_host "av$m" "$m"
  step "recovery fail-closed (T2_AVAILABLE=$m, ${why[$m]}): refused under an attached guest exactly as before"
  if [ "$m" = n ]; then probe=(ctl "$A" "err backend report unsupported by plugin" backend)
  else probe=(ctl "$A" "ok reloads=0 " backend); fi
  timeout 60 $CL "$S" info dma \
      ctl "$A" "$REIN" "reload /x/u-$m.so --vm-paused" \
      ctl "$A" "$REIN" "reload /x/u-$m.so --reset --vm-paused" \
      "${probe[@]}" \
      ctleq "$A" "ok reloaded /x/w-$m.so" "reload /x/w-$m.so --allow-guest-gpu-loss --vm-paused" \
      > "$OUT/recovery-closed-$m.client.log" 2>&1
  result $? "T2_AVAILABLE=$m: plain and --reset refused (never reaching the plugin), the flag proceeds with no (recovery) mark"
  kill -TERM "$PID" 2>/dev/null; wait "$PID" 2>/dev/null
done
rm -rf "$RUN"
echo "overall: $([ $rc = 0 ] && echo PASS || echo FAIL)" | tee -a "$OUT/summary.txt"
exit $rc
