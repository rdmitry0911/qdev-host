#!/bin/bash
set -u
E=/srv/project/_audit_evidence_ud1_gl_pair_20261203T2229Z
OLD=/srv/project/_audit_evidence_ud1_gl_pair_20261203T2132Z
T=/srv/project/_audit_ud1_gl_pair_r2_20261203T2132Z
G=/srv/project/apple-virgl-wt-cursor-frame0/evidence/runs/ud-qmac-qdevhost-20261203/tools/qdev-gate.sh
FLOOR=42949672960
export UNIQVGPU_QMETAL_SRC="$OLD/qmetal-68a4f64c0"
export UNIQVGPU_REF_BIN_DIR="$OLD/base-41f53da/bin"
export TMPDIR="$E/tmp"
export PYTHONDONTWRITEBYTECODE=1
mkdir -p "$TMPDIR" "$E/regression"
sample() {
  local available build_available
  available=$(df -B1 --output=avail /srv/project | tail -1 | tr -d ' ')
  build_available=$(df -B1 --output=avail "$TMPDIR" | tail -1 | tr -d ' ')
  printf '%s project=%s build=%s floor=%s\n' "$(date -u +%FT%TZ)" "$available" "$build_available" "$FLOOR" >> "$E/regression/disk-monitor.log"
  [ "$available" -ge "$FLOOR" ] && [ "$build_available" -ge "$FLOOR" ]
}
if ! sample; then echo 'floor unavailable before gate' >&2; exit 90; fi
"$G" "$T" "$E/regression" py:tests/uniq-vgpu/test_gl_trust_publication.py py:tests/uniq-vgpu/test_gl_bundle_input_alias.py py:tests/uniq-vgpu/test_gl_trust_file.py py:tests/uniq-vgpu/test_guest_gl_bundle.py &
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
