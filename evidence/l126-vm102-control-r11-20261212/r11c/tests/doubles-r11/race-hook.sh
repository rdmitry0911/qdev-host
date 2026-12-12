# race-hook.sh - L126 R11c (addendum 5 (b)) controller-double hook, sourced by ctl-double.sh as $DBL_ST/hook.ctl with
# OP and the op's args.  It models the outcomes of the pinned procinv's mid-exit race (R11b exit 1, inventory-084846:
# "UNINSPECTABLE pid=1995948 why=[Errno_2]_No_such_file_or_directory:_'/proc/1995948/exe'", END rc=2) in the real
# controller's shapes (l125-stand.sh e13fa4c1): needinv's die 4 "STOP <op>: inventory incomplete: rc=2, last line
# [END rc=2], <UNINSPECTABLE;...>" before the op acts; `state`: "state <EXP>: NOT KNOWN (no status sent): <INVWHY>; "
# and exit 4; `inventory`: the helper's lines ending "END rc=2", the log "inventory -> <file> rc=1" and exit 4.
# $S/race.<OP> holds how many of the next <OP> calls fail; $S/race.<OP>.kind selects the outcome: enoent (default),
# eacces (another reason), rc3 (the same text with rc 3), state, inv.  $S/race.chain: the injected restart race also
# arms one failing inventory (the re-check).  Every injection is recorded in ctl-calls.log as "<t> RACE op=<OP> <args>".
# This is a test double: NOT controller, procinv or host evidence.
if [ -s "$S/race.$OP" ] && [ "$(cat "$S/race.$OP")" -gt 0 ]; then
  echo $(( $(cat "$S/race.$OP") - 1 )) > "$S/race.$OP"
  printf '%s RACE op=%s %s\n' "$(date +%s.%N)" "$OP" "$*" >> "$S/ctl-calls.log"   # op=: not counted as a call
  RU="UNINSPECTABLE pid=4242 why=[Errno_2]_No_such_file_or_directory:_'/proc/4242/exe'"
  case $(cat "$S/race.$OP.kind" 2>/dev/null || echo enoent) in
  enoent) [ -e "$S/race.chain" ] && { echo 1 > "$S/race.inventory"; echo inv > "$S/race.inventory.kind"; }
          die 4 "STOP $OP: inventory incomplete: rc=2, last line [END rc=2], $RU";;
  eacces) die 4 "STOP $OP: inventory incomplete: rc=2, last line [END rc=2], UNINSPECTABLE pid=4242 why=[Errno_13]_Permission_denied:_'/proc/4242/exe'";;
  rc3) die 3 "STOP $OP: inventory incomplete: rc=2, last line [END rc=2], $RU";;
  state) log "state ${1:-}: NOT KNOWN (no status sent): inventory incomplete: rc=2, last line [END rc=2], $RU; "; exit 4;;
  inv) RF="$K/inventory-$(date -u +%H%M%S.%N).txt"; printf 'BOOT 00000000-0000-4000-8000-00000000l126\n%s\nEND rc=2\n' "$RU" > "$RF"
       cat "$RF"; log "inventory -> $RF rc=1"; exit 4;;
  esac
fi
