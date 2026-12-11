#!/bin/bash
# r10-c1-fixture.sh - L126 R10: RED/GREEN of the C1 route marker on the R9 window's real arm A1 records (stdout only;
# variants are built in its own temp dir).  Fixture: window-r9-20261211/a1/ = read-only copies of
# /root/uvg/l126/archive-r9-attempt2-20261211T225010Z/arms/A1/{journal-pid1525880-boot.txt,ready.json} (laptop,
# 2026-12-11T22:50Z; qdev-host 1525880 = package A, qdev-host ea1ad23).  RED = R9's C1 command, verbatim from r9/l126-seq.sh;
# GREEN = `l126-seq.sh c1 ARMDIR PID INTID` of the sequence under test (SEQF, default ./l126-seq.sh).
# Usage: bash tests/r10-c1-fixture.sh
set -u
W=$(cd "$(dirname "$0")/.." && pwd); FX=$W/window-r9-20261211/a1; SEQF=${SEQF:-$W/l126-seq.sh}; R9=$W/r9/l126-seq.sh
P=1525880; JN=journal-pid$P-boot.txt
pass=0; fail=0; ok(){ pass=$((pass+1)); echo "PASS $1"; }; no(){ fail=$((fail+1)); echo "FAIL $1"; }
TOP=$(mktemp -d "${TMPDIR:-/tmp}/l126r10c1.XXXXXX") || exit 1; echo "TEMP $TOP"
echo "UNDER TEST: seq $(sha256sum < "$SEQF" | cut -c1-16) (RED: r9 seq $(sha256sum < "$R9" | cut -c1-16))"
[ "$(sha256sum < "$FX/$JN" | cut -c1-64)" = f5fb7f0a0950b586ed49ec4dff5c55ce72cbc30549bf6465f78032ebae9841ff ] \
  && [ "$(sha256sum < "$FX/ready.json" | cut -c1-64)" = c91516d9806a11cb4332d60e3078fd0a5253a781695e5e619347cb928edd3705 ] \
  || { echo "FIXTURE: the A1 records are not at their pins"; exit 2; }
echo "fixture: $(grep -c '' "$FX/$JN") lines; init lines $(grep -c -F 'intx_init OK, INTA# level (irq=intx, no MSI capability)' "$FX/$JN"); raise_irq intx lines $(grep -c -E 'raise_irq #[0-9]+: intx asserts=' "$FX/$JN"); route lines $(grep -c -F 'irq: the client now triggers' "$FX/$JN")"
# mk NAME [FILTER...]: an arm dir NAME with the journal passed through FILTER (a command reading stdin) and ready.json
mk(){ local d=$TOP/$1; shift; mkdir -p "$d" || exit 1; cp "$FX/ready.json" "$d/"
  if [ $# = 0 ]; then cp "$FX/$JN" "$d/"; else "$@" < "$FX/$JN" > "$d/$JN"; fi; echo "$d"; }
c1(){ C1OUT=$(timeout 30 bash "$SEQF" c1 "$1" "$2" "$3" 2>&1); C1RC=$?; }
expect_fail(){ # NAME DIR PID INTID TEXT: rc 1, the named reason, no c1-route.n
  c1 "$2" "$3" "$4"
  if [ $C1RC = 1 ] && grep -q -F -- "$5" <<<"$C1OUT" && [ ! -e "$2/c1-route.n" ]; then ok "$1: rc 1 [$C1OUT]"; else no "$1: rc $C1RC [$C1OUT]"; fi; }

# RED: R9's C1 command (verbatim text from the ruled R9 sequence) on the real A1 journal: the STOP of 22:46:02Z
r9cmd=$(grep -o "n=\\\\\$(grep -c -F 'irq: the client now triggers intx' [^)]*)" "$R9" | head -n 1)
[ -n "$r9cmd" ] && ok "RED source: R9's C1 command found in r9/l126-seq.sh [$r9cmd]" || no "RED source: R9's C1 command not found"
D=$(mk red); n=$(grep -c -F 'irq: the client now triggers intx' "$D/$JN"); r=$?
[ "$r" = 1 ] && [ "$n" = 0 ] && ok "RED: R9's marker on the real A1 journal counts $n route lines (grep rc $r): the R9 C1 step fails -> the 22:46:02Z STOP" \
  || no "RED: R9's marker counted [$n] rc $r"

# GREEN: the real A1 records (package A, ea1ad23)
D=$(mk green); c1 "$D" $P 37
if [ $C1RC = 0 ] && grep -q -E "^init=1 raise=[1-9][0-9]* intid=37 hb=\[2026-12-11T22:46:00.607Z hb irqs=39617 dropped=0 intx_fail_total=0 intx_fail_open=0 " "$D/c1-route.n"; then
  ok "GREEN A1 (real): rc 0, c1-route.n [$(cut -c1-120 "$D/c1-route.n")]"; else no "GREEN A1 (real): rc $C1RC [$C1OUT]"; fi
# GREEN B shape: package B's raise line (3188f8e l.739) appends mapper_reasserts=M last; the init line is the same text
D=$(mk greenB sed -E 's/(raise_irq #[0-9]+: intx asserts=[0-9]+ reasserts=[0-9]+ held=[0-9]+ suppressed=[0-9]+)$/\1 mapper_reasserts=0/')
grep -q 'mapper_reasserts=0$' "$D/$JN" && c1 "$D" $P 37
[ $C1RC = 0 ] && [ -s "$D/c1-route.n" ] && ok "GREEN B line shape (mapper_reasserts appended): rc 0" || no "GREEN B line shape: rc $C1RC [$C1OUT]"

# negatives on the same records
expect_fail "NEG no raise_irq line (the coordinator's negative)" "$(mk noraise grep -v -E 'raise_irq #')" $P 37 "C1: no INTx raise line of qdev-host[$P]"
expect_fail "NEG raise lines of the MSI form only" "$(mk msiraise sed -E 's/raise_irq #([0-9]+): intx asserts=.*/raise_irq #\1: msi_enabled=1/')" $P 37 "C1: no INTx raise line"
expect_fail "NEG raise lines of the held form only" "$(mk heldraise sed -E 's/raise_irq #([0-9]+): intx asserts=.*/raise_irq #\1: held over a guest memory map change/')" $P 37 "C1: no INTx raise line"
expect_fail "NEG no init line" "$(mk noinit grep -v -F 'intx_init OK')" $P 37 "C1: no INTx-only init line of qdev-host[$P]"
expect_fail "NEG the auto-mode init line (MSI possible, not INTx-only)" "$(mk autoinit sed 's/(irq=intx, no MSI capability)/(irq=auto: MSI once the guest enables it)/')" $P 37 "C1: no INTx-only init line"
D=$(mk otherpid); cp "$D/$JN" "$D/journal-pid1525881-boot.txt"
expect_fail "NEG another PID: the A1 lines are qdev-host[$P]'s, C1 bound to 1525881" "$D" 1525881 37 "C1: no INTx-only init line of qdev-host[1525881]"
expect_fail "NEG the expected INTID differs from the watcher's (38)" "$(mk intid)" $P 38 "ready.json is not this PID and INTID"
D=$(mk hbfail); sed 's/intx_fail_total=0 intx_fail_open=0/intx_fail_total=1 intx_fail_open=1/' "$FX/ready.json" > "$D/ready.json"
expect_fail "NEG a heartbeat with INTx trigger failures" "$D" $P 37 "ready.json is not this PID and INTID"
D=$(mk notok); sed 's/"ok": true/"ok": false/' "$FX/ready.json" > "$D/ready.json"
expect_fail "NEG ready.json not ok" "$D" $P 37 "ready.json is not this PID and INTID"
D=$(mk readypid); sed "s/\"pid\": $P,/\"pid\": 1525881,/" "$FX/ready.json" > "$D/ready.json"
expect_fail "NEG ready.json of another qdev-host PID" "$D" $P 37 "ready.json is not this PID and INTID"
D=$(mk nojournal); mv "$D/$JN" "$D/$JN.moved"
expect_fail "NEG no boot journal" "$D" $P 37 "C1: pid [$P] / INTID [37] / journal"
echo "SUMMARY pass=$pass fail=$fail (temp $TOP kept)"; [ $fail = 0 ]
