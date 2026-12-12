#!/bin/bash
# r11-c4-fixture.sh - L126 R11: RED/GREEN of the C4 "Host command timeout" check on the R10 window's real arm A1 records
# (stdout only; variants are built in its own temp dir).  Fixture: window-r10-20261211/a1-arch/ = read-only copies of
# /root/uvg/l126/archive-r10-attempt1-20261211T232256Z/arms/A1/ (laptop, 2026-12-11T23:23Z; every file matches the stand
# MANIFEST.sha256).  RED = R10's tboot (G_TFINAL of r10/l126-seq.sh, monitor r10/l126-mon.py 57a8282d) on the real body:
# the 23:18:45Z STOP.  GREEN = R11 (SEQF / MONF, default r11w/): (1) the predicate excludes the `log` tool's own record
# and (2), independently of how macOS evaluates that predicate, the monitor's C4 count drops exactly that record of the
# query sent (`logcount --self-pred "$C4_PRED"`, the real record's shape with '--predicate' '<C4_PRED>' in its args).
# Usage: bash tests/r11-c4-fixture.sh
set -u
W=$(cd "$(dirname "$0")/.." && pwd); FX=$W/window-r10-20261211/a1-arch; SEQF=${SEQF:-$W/r11w/l126-seq.sh}
MONF=${MONF:-$W/r11w/l126-mon.py}; R10=$W/r10/l126-seq.sh; M10=$W/r10/l126-mon.py; DSSH=$W/tests/doubles-r11/ssh
pass=0; fail=0; ok(){ pass=$((pass+1)); echo "PASS $1"; }; no(){ fail=$((fail+1)); echo "FAIL $1"; }
TOP=$(mktemp -d "${TMPDIR:-/tmp}/l126r11c4.XXXXXX") || exit 1; echo "TEMP $TOP"
echo "UNDER TEST: seq $(sha256sum < "$SEQF" | cut -c1-16), mon $(sha256sum < "$MONF" | cut -c1-16) (RED: r10 seq $(sha256sum < "$R10" | cut -c1-16), mon $(sha256sum < "$M10" | cut -c1-16))"
[ "$(sha256sum < "$FX/g/tboot.body" | cut -c1-64)" = dd70ef82accee4007d0bf7d00b53bd9b1e5d652f52f534b885f046524028e378 ] \
  && [ ! -s "$FX/g/tboot.err" ] && [ "$(cat "$FX/guest-boot-epoch")" = 1797030755 ] || { echo "FIXTURE: the A1 records are not at their pins"; exit 2; }
E=1797030755; SELFRE='^[0-9-]+ [0-9:.]+ +Df +log\[[0-9]+:[0-9a-f]+\] \[com\.apple\.log:\] log run noninteractively, '
# the real VM 104 emitter (evidence-20261210/n1-20261210.log line 31356, kernel[0] (AppleParavirtIOSurface)), in compact form
KLINE='2026-12-12 01:15:00.000000 E  kernel[0:1a2b] (AppleParavirtIOSurface) IOReturn IOSurfaceParavirtMapperDevice::do_host_mapping_gated(IOSurfaceParavirtMappingInternal *, uint32_t): IOSurfaceParavirtMapperDevice: Host command timeout (command=0x2, mapping_id=114, timeout=60 seconds)'
gv(){ # FILE VAR: the guest command text VAR as the sequence builds it (its heredoc, plus C4_PRED and the R11 substitution)
  bash -c 'source <(awk -v v="$2" "/^C4_PRED=/{print} \$0 ~ \"^read -r -d .. \"v\" <<.G.\$\" {f=1} f{print} f && /^G\$/{f=0} \$0 ~ \"^\"v\"=\\\\\$\\\\{\"v{print}" "$1"); printf "%s\n" "${!2}"' _ "$1" "$2"; }
pred(){ grep -o -E -- "--predicate '[^']*'" | head -n 1 | sed -e "s/^--predicate '//" -e "s/'\$//"; }
lc(){ # NAME MON BODY [EXTRA...]: the sequence's tboot logcount arguments on BODY; sets LRC, LOUT, LJ
  local n=$1 m=$2 b=$3; shift 3; LJ=$TOP/$n.json
  LOUT=$(timeout 30 python3 -I "$m" logcount --gnow --body "$b" --err "$FX/g/tboot.err" --boot-epoch "$E" \
    --idrec "$FX/guest-id.json" --pat 'Host command timeout' --max 0 --since "$E" "$@" --out "$LJ" 2>&1); LRC=$?; }
jf(){ python3 -I -c 'import json,sys; j=json.load(open(sys.argv[1])); print(j.get("ok"), j.get("entries"), j.get("matches"), j.get("self_records"))' "$1" 2>&1; }
variant(){ # NAME SED-EXPR [EXTRA-LINE]: the real body edited (header kept), optionally one line appended
  sed -E -e "$2" "$FX/g/tboot.body" > "$TOP/$1.body"; [ $# -lt 3 ] || echo "$3" >> "$TOP/$1.body"; echo "$TOP/$1.body"; }
expect(){ # NAME WANT-JF WANT-RC(0|fail) [TEXT]
  local r=bad; { [ "$3" = 0 ] && [ $LRC = 0 ]; } && r=ok; { [ "$3" = fail ] && [ $LRC != 0 ]; } && r=ok
  if [ "$(jf "$LJ")" = "$2" ] && [ $r = ok ]; then ok "$1 -> rc $LRC [$(jf "$LJ")] ${4:-}"
  else no "$1 -> rc $LRC [$(jf "$LJ")] want [$2] rc $3 [$LOUT]"; fi; }

echo "fixture: tboot.body $(grep -c '' "$FX/g/tboot.body") lines; the stand's c4-boot.json [$(jf "$FX/c4-boot.json")]"
P10=$(gv "$R10" G_TFINAL | pred); P11=$(gv "$SEQF" G_TFINAL | pred); X=' AND NOT (process == "log" AND subsystem == "com.apple.log")'
# 1. the cause, on the real body
n=$(tail -n +3 "$FX/g/tboot.body" | grep -c ''); s=$(tail -n +3 "$FX/g/tboot.body" | grep -c -E "$SELFRE")
[ "$(sed -n 2p "$FX/g/tboot.body" | cut -c1-9)" = Timestamp ] && [ "$n" = 1 ] && [ "$s" = 1 ] \
  && ok "real body: 1 entry after the compact header, the log tool's own record (process log, [com.apple.log:], 'log run noninteractively')" \
  || no "real body: entries $n, self records $s"
[ -n "$P10" ] && grep -q -F -- "'--predicate' '$P10'" "$FX/g/tboot.body" \
  && ok "cause: the record's args carry R10's G_TFINAL predicate verbatim [$P10], which contains the pattern C4 counts" || no "cause: [$P10]"
# 2. RED: R10 (monitor 57a8282d, no --self-pred) on the real body = the 23:18:45Z STOP, the stand's own record
lc red "$M10" "$FX/g/tboot.body"
[ $LRC = 3 ] && grep -q -F "1 line(s) match 'Host command timeout' (want <= 0)" <<<"$LOUT" && [ "$(jf "$LJ")" = "$(jf "$FX/c4-boot.json")" ] \
  && ok "RED: R10 monitor on the real body -> rc 3 [$(jf "$LJ")] = the stand's c4-boot.json" || no "RED: rc $LRC [$LOUT] [$(jf "$LJ")]"
# 3. the R11 sequence: one predicate source for the guest query and the monitor, on both C4 reads
[ "$P11" = "$P10$X" ] && ok "R11 predicate = R10's + [$X]" || no "R11 predicate [$P11]"
[ "$(grep -c -E "^C4_PRED='$(sed 's/[][\\.*^$()]/\\&/g' <<<"$P11")'\$" "$SEQF")" = 1 ] && ok "C4_PRED is that predicate, defined once" || no "C4_PRED definition"
[ "$(diff <(gv "$R10" G_TFINAL) <(gv "$SEQF" G_TFINAL) | grep -c '^[<>]')" = 2 ] && ok "R11 G_TFINAL (as sent) differs from R10's in the log show line only" \
  || no "G_TFINAL diff: $(diff <(gv "$R10" G_TFINAL) <(gv "$SEQF" G_TFINAL) | head -4)"
c=$(grep -c -F '"${G_TFINAL//@EPOCH@/$e}"' "$SEQF"); d=$(grep -c -F -- "--pat 'Host command timeout' --max 0 --since \"\$e\" --self-pred \"\$C4_PRED\" --proc kernel --strict --out \"\$A/c4-" "$SEQF")
[ "$c" = 2 ] && [ "$d" = 2 ] && ok "tboot and tfinal both send G_TFINAL and both count with --self-pred \"\$C4_PRED\" --proc kernel --strict" || no "uses: G_TFINAL $c, C4 arguments $d"
# 4. GREEN on the real body: the R11 monitor, given the predicate the real query was sent with, drops its record: 0/0
lc g-real "$MONF" "$FX/g/tboot.body" --self-pred "$P10"; expect "GREEN real body, --self-pred <the sent predicate>" "True 0 0 1" 0 "(the self record dropped)"
# 5. GREEN, both outcomes of the R11 predicate on 25G83: honoured (no record) / not honoured (the record with P11 args)
B=$(variant honoured "/$SELFRE/d"); lc g-hon "$MONF" "$B" --self-pred "$P11"; expect "GREEN predicate honoured (the record absent)" "True 0 0 0" 0
B=$(variant ignored "s/'--predicate' '.*'\$/'--predicate' '$(sed 's/[&/\]/\\&/g' <<<"$P11")'/"); lc g-ign "$MONF" "$B" --self-pred "$P11"
grep -q -F -- "'--predicate' '$P11'" "$B" && expect "GREEN predicate not honoured (the record returned with the R11 args)" "True 0 0 1" 0 "(dropped by the monitor)" || no "variant ignored: no R11 args"
# 6. what must still count
lc k-real "$MONF" "$(variant kern '' "$KLINE")" --self-pred "$P10"; expect "kernel line + the real record: the IOSurfaceParavirtMapperDevice line still fails C4" "False 1 1 1" fail
lc k-only "$MONF" "$(variant kern2 "/$SELFRE/d" "$KLINE")" --self-pred "$P11"; expect "kernel line alone (R11 predicate): still fails C4" "False 1 1 0" fail
lc s-other "$MONF" "$FX/g/tboot.body" --self-pred "$P11"; expect "a self record whose args lack the sent predicate (R10 args, R11 sent) still counts" "False 1 1 0" fail
B=$(variant noargs "s/'--predicate' '.*'\$/'--predicate-file' 'x' # Host command timeout/"); lc s-noarg "$MONF" "$B" --self-pred "$P11"
expect "a self-shaped record with no '--predicate' argument still counts" "False 1 1 0" fail
B=$(variant typed "s/ Df log\[/ E  log[/"); lc s-type "$MONF" "$B" --self-pred "$P10"; expect "the record with another type (E, not Df) still counts" "False 1 1 0" fail
B=$(variant otherlog "/$SELFRE/d" "2026-12-12 01:18:42.000 Df log[1065:2847] [com.apple.log:] Host command timeout seen in a log stream"); lc s-olog "$MONF" "$B" --self-pred "$P11"
expect "another process-log com.apple.log line with the pattern still counts" "False 1 1 0" fail
B=$(variant othersub "s/\[com\.apple\.log:\]/[com.apple.logd:]/"); lc s-sub "$MONF" "$B" --self-pred "$P10"; expect "the record shape under another subsystem still counts" "False 1 1 0" fail
lc s-empty "$MONF" "$FX/g/tboot.body" --self-pred ""; [ $LRC != 0 ] && grep -q -- '--self-pred is empty' <<<"$LOUT" && ok "--self-pred '' is refused" || no "--self-pred '': rc $LRC [$LOUT]"
# 7. the R11 monitor without --self-pred is R10's (other logcount users unchanged)
lc nosp "$MONF" "$FX/g/tboot.body"; expect "R11 monitor without --self-pred on the real body = R10's result" "False 1 1 None" fail
# 7b. (coordinator decision on consultation H1) the sequence's full C4 arguments: the self drop AND only process-kernel
# compact entries counted AND every other body line a compact entry (fail closed).  tfinal runs later in the same boot:
# its body holds tboot's record and its own, both carrying the R11 predicate
SEQA=(--self-pred "$P11" --proc kernel --strict)
SELF11=$(grep -E "$SELFRE" "$FX/g/tboot.body" | sed "s/'--predicate' '.*'\$/'--predicate' '$(sed 's/[&/\]/\\&/g' <<<"$P11")'/")
B=$(variant two "/$SELFRE/d" "$SELF11"); echo "${SELF11/01:18:41.927/01:40:02.112}" >> "$B"
lc t-two "$MONF" "$B" "${SEQA[@]}"; expect "tfinal shape: TWO self records (tboot's and tfinal's, R11 predicate) -> both dropped" "True 0 0 2" 0
B=$(variant twok "/$SELFRE/d" "$SELF11"); { echo "$KLINE"; echo "${SELF11/01:18:41.927/01:40:02.112}"; } >> "$B"
lc t-twok "$MONF" "$B" "${SEQA[@]}"; expect "two self records + the real-form kernel line -> the kernel line still fails C4" "False 1 1 2" fail
B=$(variant nonk "/$SELFRE/d" "2026-12-12 01:19:00.000 E  WindowServer[151:2f1] (IOSurface) Host command timeout mentioned by a user process"); lc t-nonk "$MONF" "$B" "${SEQA[@]}"
expect "a non-kernel entry with the text is not counted (kernel producers only: the stock IOSurface kext logs as process kernel)" "True 1 0 0" 0
B=$(variant cont "/$SELFRE/d" "    a continuation line that is not a compact entry"); lc t-cont "$MONF" "$B" "${SEQA[@]}"
[ $LRC != 0 ] && grep -q 'neither the header nor a compact log entry (fail closed)' <<<"$LOUT" && ok "an unparseable body line fails closed (rc $LRC)" || no "unparseable: rc $LRC [$LOUT]"
lc t-real "$MONF" "$FX/g/tboot.body" --self-pred "$P10" --proc kernel --strict; expect "the real body with the sequence's argument shape (sent predicate) -> 0/0" "True 0 0 1" 0
# 8. the ssh double models the record: R10's command -> returned; R11's -> not (log.selfalways: returned, R11 args); others none
ST=$TOP/st; mkdir -p "$ST/guest" "$TOP/k" || exit 1; cp "$W/tests/doubles-r11/guest-r6/tboot" "$ST/guest/tboot"
for q in disklog errlog pred; do printf 'Timestamp               Ty Process[PID:TID]\n' > "$ST/guest/$q"; done
ssh-keygen -q -t ed25519 -N '' -C '' -f "$TOP/hk"; cut -d' ' -f1,2 "$TOP/hk.pub" > "$ST/hostkey.line"
echo "10.99.0.131 $(cat "$ST/hostkey.line")" > "$TOP/kh"; echo "$E" > "$ST/boot.epoch"; echo bc:24:11:a1:6b:02 > "$ST/guest.mac"
ds(){ # TAG SEQFILE VAR: the double's output for the sequence's guest command VAR sent as TAG
  local b; b=$(gv "$2" "$3" | sed "s/@EPOCH@/$E/g")
  DBL_ST=$ST DBL_K=$TOP/k timeout 20 bash "$DSSH" -F /dev/null -o StrictHostKeyChecking=yes -o BatchMode=yes \
    -o "UserKnownHostsFile=$TOP/kh" 10.99.0.131 "printf 'L126-BEGIN %s\\n' '$1'; $b" 2>&1; }
dbody(){ { echo "GNOW=1797031121 BOOT=$E BOOTUUID=C871A1E5-DB37-48FF-B546-6E3DDF9F0EFB"; sed -n '/^Timestamp/,$p' <<<"$1" | grep -v '^L126-END'; } > "$TOP/$2.body"; echo "$TOP/$2.body"; }
o10=$(ds tboot "$R10" G_TFINAL); o11=$(ds tboot "$SEQF" G_TFINAL)
[ "$(grep -c -E "$SELFRE" <<<"$o10")" = 1 ] && grep -E "$SELFRE" <<<"$o10" | grep -q -F -- "'--predicate' '$P10'" \
  && ok "double: R10's tboot command gets the self record with R10's predicate, as the real guest did" || no "double R10: [$o10]"
lc d-red "$M10" "$(dbody "$o10" d10)"; expect "double RED: R10's monitor on the double's R10 output fails C4 as the real one did" "False 1 1 None" fail
[ "$(grep -c -E "$SELFRE" <<<"$o11")" = 0 ] && grep -q '^Timestamp' <<<"$o11" && ok "double: R11's tboot command gets no self record (predicate honoured)" || no "double R11: [$o11]"
touch "$ST/log.selfalways"; o11a=$(ds tboot "$SEQF" G_TFINAL); rm -f "$ST/log.selfalways"
grep -E "$SELFRE" <<<"$o11a" | grep -q -F -- "'--predicate' '$P11'" && ok "double log.selfalways: R11's command gets the record with the R11 predicate" || no "double selfalways: [$o11a]"
lc d-sa "$MONF" "$(dbody "$o11a" d11a)" --self-pred "$P11"; expect "double log.selfalways + R11 monitor: C4 passes, the record dropped" "True 0 0 1" 0
for v in G_DISK:disklog G_ERRLOG:errlog G_PRED:pred; do o=$(ds "${v#*:}" "$SEQF" "${v%%:*}")
  [ "$(grep -c -E "$SELFRE" <<<"$o")" = 0 ] && grep -q '^Timestamp' <<<"$o" && ok "double: ${v%%:*} (kernel / error-fault restricted) gets no self record" || no "double ${v%%:*}: [$o]"; done
echo "RESULT: $pass PASS, $fail FAIL"; [ $fail = 0 ]
