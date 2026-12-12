#!/bin/bash
# run-invrace.sh SEQ - L126 R11c addendum 5 (b): the race classifier invrace() of l126-seq.sh (sourced from SEQ: the block
# from INVRACE_MAX_S to ctlrun) on the R11b window's real controller line and its near misses.  Stdout only; exit 0 only
# when every case gives its expected result.  The `inventory` form needs the controller's inventory file: covered by the
# harness scenario invinv.
set -u
K=/nonexistent
# shellcheck disable=SC1090
source <(sed -n '/^INVRACE_MAX_S=/,/^ctlrun()/p' "$1" | head -n -1)
ok=0; bad=0
t(){ local want=$1 op=$2 line=$3 name=$4 got; invrace "$op" "$line"; got=$?
  if [ "$got" = "$want" ]; then ok=$((ok+1)); echo "PASS $name: $got"; else bad=$((bad+1)); echo "FAIL $name: $got (want $want)"; fi; }
TS=2026-12-12T08:48:46.490Z
U="UNINSPECTABLE pid=1995948 why=[Errno_2]_No_such_file_or_directory:_'/proc/1995948/exe'"
P="inventory incomplete: rc=2, last line [END rc=2],"
t 0 restart "$TS restart: STOP restart: $P $U" "the R11b exit-1 line (l125.log:53) verbatim"
t 0 restart "$TS restart: STOP restart: $P $U;${U//1995948/42}" "two ENOENT entries"
t 0 restart "$TS restart: STOP restart: $P ${U/exe/cmdline}" "ENOENT of cmdline"
t 0 halted "$TS halted: STOP halted: $P $U" "the needinv STOP of another op (halted)"
t 1 restart "$TS restart: STOP restart: $P ${U/Errno_2]_No_such_file_or_directory/Errno_13]_Permission_denied}" "another reason (EACCES)"
t 1 restart "$TS restart: STOP restart: $P ${U/pid=1995948/pid=7}" "the path names another pid"
t 1 restart "$TS restart: STOP restart: $P ${U/exe/fd\/3}" "ENOENT of an fd (not exe/cmdline/environ)"
t 1 restart "$TS restart: STOP restart: $P $U;UNINSPECTABLE pid=9 why=exe_unreadable_x" "one entry of another kind"
t 1 restart "$TS halted: STOP halted: $P $U" "another op's line"
t 1 restart "$TS restart: STOP restart: inventory incomplete: rc=2, last line [], $U" "a truncated inventory (no END line)"
t 1 restart "$TS restart: STOP restart: inventory incomplete: rc=2, last line [END rc=2], " "no UNINSPECTABLE entry (a parse error)"
t 1 restart "$TS restart: STOP restart: drain: still in flight after 35 s: x" "another STOP"
t 0 state "$TS state: state 104: NOT KNOWN (no status sent): $P $U; " "state NOT KNOWN from the race alone"
t 1 state "$TS state: state 104: NOT KNOWN (no status sent): $P $U; record [102]; " "state: the race and another reason"
t 1 state "$TS state: state 104: NOT KNOWN (no status sent): record [102]; " "state: another reason only"
echo "SUMMARY $ok/$((ok+bad)) as expected"
[ "$bad" = 0 ]
