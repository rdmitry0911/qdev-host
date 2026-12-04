#!/bin/bash
set -u
E=/srv/project/_audit_evidence_w1_stage_fix_cRgNRu
T=/srv/project/_audit_ud1_w1_close_integration_20261204T0005Z
G=/srv/project/apple-virgl-wt-cursor-frame0/evidence/runs/ud-qmac-qdevhost-20261203/tools/qdev-gate.sh
FLOOR=42949672960
export UNIQVGPU_QMETAL_SRC=/srv/project/_audit_evidence_ud1_gl_pair_20261203T2132Z/qmetal-68a4f64c0
export UNIQVGPU_BIN_DIR="$T/bin"
export TMPDIR="$E/tmp"
export PYTHONDONTWRITEBYTECODE=1
mkdir -p "$TMPDIR" "$E/regression"
sample() {
  project_available=$(df -B1 --output=avail /srv/project | tail -1 | tr -d ' ')
  tmp_available=$(df -B1 --output=avail /tmp | tail -1 | tr -d ' ')
  printf '%s project=%s tmp=%s floor=%s\n' "$(date -u +%FT%TZ)" "$project_available" "$tmp_available" "$FLOOR" >> "$E/regression/disk-monitor.log"
  [ "$project_available" -ge "$FLOOR" ] && [ "$tmp_available" -ge "$FLOOR" ]
}
if ! sample; then echo 'floor unavailable before gate' >&2; exit 90; fi
/srv/project/_audit_evidence_ud1_w1_standalone_20261203T2340Z/test-gl-trust-path > "$E/regression/path-native.log" 2>&1 || exit $?
/srv/project/_audit_evidence_ud1_gl_pair_20261203T2210Z/signature-fields-test > "$E/regression/signature-native.log" 2>&1 || exit $?
"$G" "$T" "$E/regression" py:tests/uniq-vgpu/test_gl_trust_file.py &
child=$!
while kill -0 "$child" 2>/dev/null; do
  if ! sample; then
    echo 'floor reached; stopping owned process group' >&2
    kill -TERM -- "-$$"
    exit 90
  fi
  sleep 1
done
wait "$child"; rc=$?
sample || { echo 'floor reached at completion' >&2; exit 90; }
exit "$rc"
