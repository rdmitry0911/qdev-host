#!/bin/bash
set -u
tree=/srv/project/_audit_ud1_gl_pair_r2_20261203T2132Z
evidence="$tree/evidence/audit-ud1-w2-on-w1-main-20261204"
old=/srv/project/_audit_evidence_ud1_gl_pair_20261203T2132Z
gate=/srv/project/apple-virgl-wt-cursor-frame0/evidence/runs/ud-qmac-qdevhost-20261203/tools/qdev-gate.sh
floor=42949672960
export UNIQVGPU_QMETAL_SRC="$old/qmetal-68a4f64c0"
export UNIQVGPU_REF_BIN_DIR="$old/base-41f53da/bin"
export TMPDIR="$evidence/tmp"
export PYTHONDONTWRITEBYTECODE=1
mkdir -p "$TMPDIR" "$evidence/regression"
sample() {
  local available
  available=$(df -B1 --output=avail /srv/project | tail -1 | tr -d ' ')
  printf '%s project=%s floor=%s\n' "$(date -u +%FT%TZ)" "$available" "$floor" >> "$evidence/regression/disk-monitor.log"
  [ "$available" -ge "$floor" ]
}
sample || { echo 'disk floor unavailable' >&2; exit 90; }
"$gate" "$tree" "$evidence/regression" py:tests/uniq-vgpu/test_gl_bundle_input_alias.py py:tests/uniq-vgpu/test_guest_gl_bundle.py &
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
sample || { echo 'disk floor reached at completion' >&2; exit 90; }
exit "$rc"
