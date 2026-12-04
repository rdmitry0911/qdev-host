#!/bin/bash
set -euo pipefail
T=/srv/project/_audit_ud1_w1_close_integration_20261204T0005Z
E=/srv/project/_audit_evidence_ud1_gl_ipsw_text_20261204T0115Z
G=/srv/project/apple-virgl-wt-cursor-frame0/evidence/runs/ud-qmac-qdevhost-20261203/tools/qdev-gate.sh
export UNIQVGPU_QMETAL_SRC=/srv/project/_audit_evidence_ud1_gl_pair_20261203T2132Z/qmetal-68a4f64c0
export UNIQVGPU_BIN_DIR="$T/bin"
export PYTHONDONTWRITEBYTECODE=1
floor=42949672960
mkdir -p "$E/trust-regression"
for dir in /srv/project /tmp; do
    available=$(df -B1 --output=avail "$dir" | tail -1 | tr -d ' ')
    printf '%s available=%s floor=%s\n' "$dir" "$available" "$floor" >> "$E/disk.log"
    [ "$available" -ge "$floor" ]
done
/srv/project/_audit_evidence_ud1_gl_input_close_20261204T0104Z/test-snapshot-v2 \
    /srv/project/_audit_evidence_ud1_gl_input_close_20261204T0104Z/input-fault-v2.so > "$E/snapshot-control.log" 2>&1
/srv/project/_audit_evidence_w1_stage_fix_cRgNRu/test-stage-v2 \
    /srv/project/_audit_evidence_w1_stage_fix_cRgNRu/stage-fault-v2.so > "$E/stage-control.log" 2>&1
/srv/project/_audit_evidence_ud1_w1_standalone_20261203T2340Z/test-gl-trust-path > "$E/path-control.log" 2>&1
"$G" "$T" "$E/trust-regression" py:tests/uniq-vgpu/test_gl_trust_file.py
for dir in /srv/project /tmp; do
    available=$(df -B1 --output=avail "$dir" | tail -1 | tr -d ' ')
    printf '%s available=%s floor=%s\n' "$dir" "$available" "$floor" >> "$E/disk.log"
    [ "$available" -ge "$floor" ]
done
