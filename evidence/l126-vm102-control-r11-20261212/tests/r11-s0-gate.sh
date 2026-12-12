#!/bin/bash
# r11-s0-gate.sh - L126 R11: the guest.pw admission of stage-r11/l126-s0-r11.sh (stdout only; its own temp dir).  Runs
# the wrapper's own K-listing line and guest.pw gate (extracted verbatim; only K and, for the one positive case, the
# required owner "root root" -> this user's, since a root-owned file cannot be made here) against temp K dirs.
# Usage: bash tests/r11-s0-gate.sh
set -u
W=$(cd "$(dirname "$0")/.." && pwd); S0=${S0F:-$W/stage-r11/l126-s0-r11.sh}
pass=0; fail=0; ok(){ pass=$((pass+1)); echo "PASS $1"; }; no(){ fail=$((fail+1)); echo "FAIL $1"; }
TOP=$(mktemp -d "${TMPDIR:-/tmp}/l126r11s0.XXXXXX") || exit 1; echo "TEMP $TOP"; echo "UNDER TEST: $(sha256sum < "$S0" | cut -c1-16) $S0"
LST=$(grep -F "X=\$(cd \"\$K\" && find . -mindepth 1 -maxdepth 1 ! -name bin ! -name params ! -name 'archive-*'" "$S0")
LST2=$(grep -F '[ -z "$X" ] || refuse "$K holds earlier L126 records' "$S0")
GATE=$(awk '/^# R11: the coordinator-placed guest.pw/{f=1} f{print} f && /^echo "  guest.pw: /{exit}' "$S0")
[ -n "$LST" ] && [ -n "$LST2" ] && [ "$(grep -c '' <<<"$GATE")" = 5 ] && ok "extracted: the K-listing line and the 5-line guest.pw gate" || { no "extraction [$GATE]"; echo "RESULT: $pass PASS, $fail FAIL"; exit 1; }
SECRET="s0-gate-secret-$$"
run(){ # NAME OWNER-SUBST(0|1): the listing + gate on $TOP/NAME as K; sets GRC, GOUT
  local K=$TOP/$1 g=$GATE; [ "$2" = 1 ] && g=${g//\"regular file 600 root root\"/\"regular file 600 $(id -un) $(id -gn)\"}
  GOUT=$(K=$K bash -c 'set -u; refuse(){ echo "REFUSE: $*; nothing changed"; exit 9; }; '"$LST"'; '"$LST2"'; '"$g" 2>&1); GRC=$?; }
mkk(){ mkdir -p "$TOP/$1/bin" "$TOP/$1/archive-x" && : > "$TOP/$1/params" && echo "$TOP/$1"; }
pw(){ (umask 077; printf '%s\n' "$SECRET" > "$1"); }
k=$(mkk good); pw "$k/guest.pw"; run good 1
[ $GRC = 0 ] && grep -q '^  guest.pw: regular file 600 ' <<<"$GOUT" && ! grep -q -F "$SECRET" <<<"$GOUT" && ok "present, regular, 0600, owner as required: admitted; the content not printed [$GOUT]" || no "good: rc $GRC [$GOUT]"
run good 0; [ $GRC = 9 ] && grep -q 'root:root 0600' <<<"$GOUT" && ok "the same file not root-owned: refused (the real gate wants root root) [rc 9]" || no "owner: rc $GRC [$GOUT]"
k=$(mkk absent); run absent 1; [ $GRC = 9 ] && grep -q 'no coordinator-placed' <<<"$GOUT" && ok "absent: refused" || no "absent: rc $GRC [$GOUT]"
k=$(mkk empty); (umask 077; : > "$k/guest.pw"); run empty 1; [ $GRC = 9 ] && ok "empty: refused" || no "empty: rc $GRC [$GOUT]"
k=$(mkk mode); pw "$k/guest.pw"; chmod 0640 "$k/guest.pw"; run mode 1; [ $GRC = 9 ] && grep -q 'regular file 640' <<<"$GOUT" && ok "0640: refused" || no "0640: rc $GRC [$GOUT]"
k=$(mkk link); pw "$TOP/real.pw"; ln -s "$TOP/real.pw" "$k/guest.pw"; run link 1; [ $GRC = 9 ] && ok "symlink to a 0600 file: refused" || no "symlink: rc $GRC [$GOUT]"
k=$(mkk dir); mkdir -m 0600 "$k/guest.pw"; run dir 1; [ $GRC = 9 ] && ok "a directory named guest.pw: refused" || no "dir: rc $GRC [$GOUT]"
k=$(mkk extra); pw "$k/guest.pw"; pw "$k/guest.pw.old"; run extra 1; [ $GRC = 9 ] && grep -q 'holds earlier L126 records \[guest.pw.old \]' <<<"$GOUT" && ok "another file beside it (guest.pw.old): the K listing still refuses" || no "extra: rc $GRC [$GOUT]"
k=$(mkk latch); pw "$k/guest.pw"; : > "$k/L126.STOP"; run latch 1; [ $GRC = 9 ] && grep -q 'L126.STOP' <<<"$GOUT" && ok "a latch beside it: refused as before" || no "latch: rc $GRC [$GOUT]"
# the wrapper touches guest.pw only by name (find's exclusion) and $GP only in stat / test operators and messages
u=$(grep -n -F 'guest.pw' "$S0" | grep -v '^[0-9]*:#' | grep -v -E "! -name guest.pw|GP=\\\$K/guest.pw;|echo \"  guest.pw: " ); g=$(grep -n -E '\$GP([^A-Za-z_]|$)' "$S0" | grep -v -E "GP=\\\$K/guest.pw; GPS=\\\$\(stat -c '%F %a %U %G' \"\\\$GP\" 2>&1\)|\[ ! -L \"\\\$GP\" \] && \[ -f \"\\\$GP\" \] && \[ -s \"\\\$GP\" \]|refuse \"no coordinator-placed \\\$GP ")
[ -z "$u" ] && [ -z "$g" ] && ok "static: guest.pw / \$GP appear only in the find exclusion, stat, -L/-f/-s and messages (never read, copied or moved)" || no "static: [$u] [$g]"
grep -q -E '^E=\(\); \[ -z "\$\(ls -A \$K/bin\)" \] \|\| E\+=\(bin\); \[ -e "\$K/params" \] && E\+=\(params\)$' "$S0" && ok "the pre-window archive still moves only bin/ and params" || no "archive set changed"
echo "RESULT: $pass PASS, $fail FAIL"; [ $fail = 0 ]
