#!/bin/bash
# r11-mon-fixture.sh - L126 R11: the monitor's guest-record parsers changed by the consultation (stdout only; its own temp
# dir): H2 `drv` (VM 102's GL kext dev.uniqvgpu.armgl admitted as exactly one record, pinned by the first boot), H5 `pred`
# (the IOSurfaceRoot control line, process kernel), H11 `tools` (26 tools).  RED = the R10 monitor (r10/l126-mon.py
# 57a8282d) on the same inputs.  The kmutil body is the doubles' shape (no real VM 102 kmutil record exists: P0 = A1's
# drv records it); the armgl line uses the real bundle id (VM 102's ESP config, L117 S0 copy esp-config.plist l.203-207).
# Usage: bash tests/r11-mon-fixture.sh
set -u
W=$(cd "$(dirname "$0")/.." && pwd); MONF=${MONF:-$W/r11w/l126-mon.py}; M10=$W/r10/l126-mon.py
pass=0; fail=0; ok(){ pass=$((pass+1)); echo "PASS $1"; }; no(){ fail=$((fail+1)); echo "FAIL $1"; }
TOP=$(mktemp -d "${TMPDIR:-/tmp}/l126r11mon.XXXXXX") || exit 1; echo "TEMP $TOP"
echo "UNDER TEST: mon $(sha256sum < "$MONF" | cut -c1-16) (RED: r10 mon $(sha256sum < "$M10" | cut -c1-16))"
H='Index Refs Address            Size       Wired      Name (Version) UUID <Linked Against>'
K1='    1  168 0                  0          0          com.apple.kpi.bsd (25.2.0) 0F5A1B8E-1111-3222-8333-944455556601 <>'
S1='  158    0 0xfffffe0007e4c000 0x2c000    0x2c000    com.apple.driver.AppleParavirtGPUIOGPUFamily (1) A232D9E4-1111-3222-8333-944455556602 <131 94 7 6 3 1>'
S2='  159    0 0xfffffe0007e78000 0x8000     0x8000     com.apple.iokit.AppleParavirtIOSurface (1) 7A448A27-1111-3222-8333-944455556603 <94 7 6 3 1>'
GL='  175    0 0xfffffe000a120000 0x4000     0x4000     dev.uniqvgpu.armgl (1) 11111111-2222-3333-4444-555555555555 <94 7 6 3 1>'
GL2='  175    0 0xfffffe000a120000 0x4000     0x4000     dev.uniqvgpu.armgl (1) 99999999-2222-3333-4444-555555555555 <94 7 6 3 1>'
GLV='  175    0 0xfffffe000a120000 0x4000     0x4000     dev.uniqvgpu.armgl (2) 11111111-2222-3333-4444-555555555555 <94 7 6 3 1>'
BR='  176    0 0xfffffe000a130000 0x4000     0x4000     dev.uniqvgpu.armbridge (1) 22222222-2222-3333-4444-555555555555 <94 7 6 3 1>'
AC='  177    0 0xfffffe000a140000 0x4000     0x4000     dev.uniqvgpu.armaccel (1) 33333333-2222-3333-4444-555555555555 <94 7 6 3 1>'
body(){ local n=$1; shift; printf '%s\n' "No variant specified, falling back to release" "$H" "$@" > "$TOP/$n.body"; echo "$TOP/$n.body"; }
drv(){ # NAME MON BODY [PIN]: sets DRC DOUT
  local p=(); [ -n "${4:-}" ] && p=(--pin "$4"); DOUT=$(timeout 30 python3 -I "$2" drv --body "$3" "${p[@]}" --out "$TOP/$1.json" 2>&1); DRC=$?; }
# H2
B=$(body gl "$K1" "$S1" "$S2" "$GL"); drv red-gl "$M10" "$B"
[ $DRC != 0 ] && grep -q 'a uniq-vgpu/virgl bundle is loaded' <<<"$DOUT" && ok "RED: the R10 monitor fails VM 102's admitted GL kext record [$DOUT]" || no "RED gl: rc $DRC [$DOUT]"
drv gl "$MONF" "$B" "$TOP/pin.json"
[ $DRC = 0 ] && [ -f "$TOP/pin.json" ] && python3 -I -c 'import json,sys; j=json.load(open(sys.argv[1])); assert j["gl"]["version"] == "1" and j["gl"]["uuid"] == "11111111-2222-3333-4444-555555555555"' "$TOP/pin.json" \
  && ok "GREEN: the stock pair + exactly one dev.uniqvgpu.armgl record -> ok; the first boot's pin records its version and UUID [$DOUT]" || no "gl: rc $DRC [$DOUT]"
drv gl-again "$MONF" "$B" "$TOP/pin.json"; [ $DRC = 0 ] && ok "a later arm with the same armgl version/UUID -> ok" || no "gl again: rc $DRC [$DOUT]"
drv gl-uuid "$MONF" "$(body gluuid "$K1" "$S1" "$S2" "$GL2")" "$TOP/pin.json"; [ $DRC != 0 ] && grep -q 'differs from the first boot' <<<"$DOUT" && ok "a later arm with another armgl UUID -> fail" || no "gl uuid: rc $DRC [$DOUT]"
drv gl-ver "$MONF" "$(body glver "$K1" "$S1" "$S2" "$GLV")" "$TOP/pin.json"; [ $DRC != 0 ] && grep -q 'differs from the first boot' <<<"$DOUT" && ok "a later arm with another armgl version -> fail" || no "gl ver: rc $DRC [$DOUT]"
drv noGL "$MONF" "$(body nogl "$K1" "$S1" "$S2")"; [ $DRC != 0 ] && grep -q 'dev.uniqvgpu.armgl: 0 loaded-kext records' <<<"$DOUT" && ok "armgl absent -> fail (the admitted tuple has three INTID 0x25 consumers)" || no "no gl: rc $DRC [$DOUT]"
drv twoGL "$MONF" "$(body twogl "$K1" "$S1" "$S2" "$GL" "$GL")"; [ $DRC != 0 ] && grep -q 'dev.uniqvgpu.armgl: 2 loaded-kext records' <<<"$DOUT" && ok "two armgl records -> fail" || no "two gl: rc $DRC [$DOUT]"
drv bridge "$MONF" "$(body br "$K1" "$S1" "$S2" "$GL" "$BR")"; [ $DRC != 0 ] && grep -q 'other than the admitted dev.uniqvgpu.armgl' <<<"$DOUT" && ok "dev.uniqvgpu.armbridge loaded -> fail" || no "bridge: rc $DRC [$DOUT]"
drv accel "$MONF" "$(body ac "$K1" "$S1" "$S2" "$GL" "$AC")"; [ $DRC != 0 ] && grep -q 'armaccel' <<<"$DOUT" && ok "dev.uniqvgpu.armaccel loaded (L117 r5f s0.out's dormant G0 probe) -> fail" || no "accel: rc $DRC [$DOUT]"
drv graft "$MONF" "$(body gr "$K1" "$S1" "$S2" "$GL" "  178    0 0xfffffe000a150000 0x4000     0x4000     org.example.Graft-arm64e (0.4.0) 44444444-2222-3333-4444-555555555555 <94 7 6 3 1>")"
[ $DRC != 0 ] && grep -q 'Graft' <<<"$DOUT" && ok "a loaded kext named Graft (R5f's G0 probe, bundle id not on record: matched by name) -> fail" || no "graft: rc $DRC [$DOUT]"
# the anisette kext (coordinator's live ESP read: CFBundleIdentifier org.applevirgl.VmmHideAnisette, CFBundleVersion 0.1.0)
AN='  180    0 0xfffffe000a160000 0x4000     0x4000     org.applevirgl.VmmHideAnisette (0.1.0) 55555555-2222-3333-4444-555555555555 <94 7 6 3 1>'
B=$(body an "$K1" "$S1" "$S2" "$GL" "$AN"); drv red-an "$M10" "$B"
[ $DRC != 0 ] && ok "RED: the R10 monitor fails the ESP's anisette kext record (its id contains virgl) [$DOUT]" || no "RED an: rc $DRC [$DOUT]"
drv an "$MONF" "$B" "$TOP/pin2.json"
[ $DRC = 0 ] && grep -q 'org.applevirgl.VmmHideAnisette (0.1.0) 55555555-2222-3333-4444-555555555555 recorded' <<<"$DOUT" \
  && python3 -I -c 'import json,sys; j=json.load(open(sys.argv[1])); assert j["ani"]["uuid"] == "55555555-2222-3333-4444-555555555555" and j["ani"]["version"] == "0.1.0"' "$TOP/pin2.json" \
  && ok "GREEN: armgl + the exact anisette record (0.1.0) -> ok, recorded not gated; the first boot's pin records its UUID" || no "an: rc $DRC [$DOUT]"
drv an-again "$MONF" "$B" "$TOP/pin2.json"; [ $DRC = 0 ] && ok "a later arm with the same anisette UUID -> ok" || no "an again: rc $DRC [$DOUT]"
drv an-uuid "$MONF" "$(body anu "$K1" "$S1" "$S2" "$GL" "${AN/55555555-/66666666-}")" "$TOP/pin2.json"; [ $DRC != 0 ] && grep -q 'VmmHideAnisette 66666666.* differs from the first boot' <<<"$DOUT" && ok "a later arm with another anisette UUID -> fail" || no "an uuid: rc $DRC [$DOUT]"
drv an-gone "$MONF" "$(body ang "$K1" "$S1" "$S2" "$GL")" "$TOP/pin2.json"; [ $DRC != 0 ] && grep -q 'VmmHideAnisette absent differs from the first boot' <<<"$DOUT" && ok "a later arm without the anisette kext the first boot had -> fail" || no "an gone: rc $DRC [$DOUT]"
drv an-new "$MONF" "$B" "$TOP/pin.json"; [ $DRC != 0 ] && grep -q 'VmmHideAnisette 55555555.* differs from the first boot' <<<"$DOUT" && ok "a later arm with the anisette kext the first boot lacked -> fail" || no "an new: rc $DRC [$DOUT]"
drv an-ver "$MONF" "$(body anv "$K1" "$S1" "$S2" "$GL" "${AN/(0.1.0)/(0.2.0)}")"; [ $DRC != 0 ] && grep -q 'version 0.2.0 is not the ESP' <<<"$DOUT" && ok "the anisette kext at another version -> fail" || no "an ver: rc $DRC [$DOUT]"
drv an-two "$MONF" "$(body an2 "$K1" "$S1" "$S2" "$GL" "$AN" "$AN")"; [ $DRC != 0 ] && grep -q 'VmmHideAnisette: 2 loaded-kext records' <<<"$DOUT" && ok "two anisette records -> fail" || no "an two: rc $DRC [$DOUT]"
drv an-other "$MONF" "$(body ano "$K1" "$S1" "$S2" "$GL" "${AN/VmmHideAnisette/VmmHideOther}")"; [ $DRC != 0 ] && grep -q 'other than the admitted' <<<"$DOUT" && ok "another org.applevirgl.* kext -> fail (the exception is the exact id only)" || no "an other: rc $DRC [$DOUT]"
drv an-warn "$MONF" "$(body anw "$K1" "$S1" "$S2" "$GL" "$AN" "kmutil: warning: org.applevirgl.VmmHideAnisette has an unexpected property")"; [ $DRC != 0 ] && grep -q 'other than the admitted' <<<"$DOUT" && ok "a non-record line naming the anisette kext -> fail closed" || no "an warn: rc $DRC [$DOUT]"
drv warn "$MONF" "$(body warn "$K1" "$S1" "$S2" "$GL" "kmutil: warning: dev.uniqvgpu.armgl has an unexpected property")"; [ $DRC != 0 ] && grep -q 'other than the admitted' <<<"$DOUT" && ok "a non-record line naming uniq-vgpu (a kmutil warning) -> fail closed" || no "warn: rc $DRC [$DOUT]"
drv virgl "$MONF" "$(body vg "$K1" "$S1" "$S2" "$GL" "${GL/dev.uniqvgpu.armgl/org.example.virgl}")"; [ $DRC != 0 ] && ok "a *virgl* bundle -> fail" || no "virgl: rc $DRC [$DOUT]"
drv stockmiss "$MONF" "$(body sm "$K1" "$S1" "$GL")"; [ $DRC != 0 ] && grep -q 'AppleParavirtIOSurface: 0 loaded entries' <<<"$DOUT" && ok "a missing stock bundle still fails (R10 rule kept)" || no "stock miss: rc $DRC [$DOUT]"
# H5: the positive control
PL='IOSurfaceRoot using IOSurfaceRootParavirtMapperInterface'
pred(){ PRC=0; POUT=$(timeout 30 python3 -I "$MONF" logcount --body "$2" --pat "$PL" --proc kernel --min 1 --out "$TOP/$1.json" 2>&1) || PRC=$?; }
printf '%s\n' 'Timestamp               Ty Process[PID:TID]' "2026-12-11 10:00:01.870 Df kernel[0:1a2] (IOSurface) $PL 0xfffffe1234567890" > "$TOP/p1.body"
pred p1 "$TOP/p1.body"; [ $PRC = 0 ] && ok "pred: the control line from process kernel -> ok [$POUT]" || no "pred p1: rc $PRC [$POUT]"
printf '%s\n' 'Timestamp               Ty Process[PID:TID]' > "$TOP/p0.body"; pred p0 "$TOP/p0.body"
[ $PRC != 0 ] && grep -q '0 line(s) match' <<<"$POUT" && ok "pred: a header-only body (the line not persisted on this boot) -> fail (P0 STOP before any measurement)" || no "pred p0: rc $PRC [$POUT]"
printf '%s\n' 'Timestamp               Ty Process[PID:TID]' "2026-12-11 10:00:01.870 Df WindowServer[151:2f1] (IOSurface) $PL 0x1" > "$TOP/p2.body"; pred p2 "$TOP/p2.body"
[ $PRC != 0 ] && ok "pred: the text from a non-kernel process -> fail" || no "pred p2: rc $PRC [$POUT]"
printf '%s\n' 'Timestamp               Ty Process[PID:TID]' "2026-12-11 10:00:02.101 Df kernel[0:1a2] (AppleParavirtGPUIOGPUFamily) AppleParavirtGPU::start: device 0xeeee" > "$TOP/p3.body"; pred p3 "$TOP/p3.body"
[ $PRC != 0 ] && ok "pred: only R10's invented 'paravirt' fixture line (no control line) -> fail" || no "pred p3: rc $PRC [$POUT]"
# H11: the tool digest set
T26=$TOP/t26.body; i=0; for t in /usr/bin/osascript /usr/bin/pmset /usr/bin/caffeinate /usr/bin/log /bin/date /usr/bin/find /usr/bin/grep /usr/sbin/ioreg /usr/bin/kmutil /usr/sbin/sysctl /sbin/ifconfig /usr/bin/sw_vers /usr/bin/true /usr/bin/stat /usr/sbin/scutil /usr/bin/pgrep /usr/bin/who /usr/bin/sed /usr/bin/awk /usr/bin/wc /usr/bin/tr /usr/bin/perl /usr/bin/defaults /usr/bin/head /usr/bin/cut /usr/bin/shasum; do
  i=$((i + 1)); printf '%064x  %s\n' "$i" "$t"; done > "$T26"; head -n 22 "$T26" > "$TOP/t22.body"
TR=$(timeout 30 python3 -I "$MONF" tools --body "$T26" --out "$TOP/t26.json" 2>&1); r=$?; [ $r = 0 ] && ok "tools: the 26-tool digest (+ defaults head cut shasum) -> ok" || no "tools 26: rc $r [$TR]"
TR=$(timeout 30 python3 -I "$MONF" tools --body "$TOP/t22.body" --out "$TOP/t22.json" 2>&1); r=$?; [ $r != 0 ] && ok "tools: R10's 22-tool body -> fail (not the exact set)" || no "tools 22: rc $r [$TR]"
TR=$(timeout 30 python3 -I "$M10" tools --body "$T26" --out "$TOP/t26r.json" 2>&1); r=$?; [ $r != 0 ] && ok "RED: the R10 monitor fails the 26-tool body" || no "RED tools: rc $r [$TR]"
echo "RESULT: $pass PASS, $fail FAIL"; [ $fail = 0 ]
