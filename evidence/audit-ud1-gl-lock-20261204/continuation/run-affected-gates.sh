#!/bin/bash
# Runs only in the enclosing gk process group with the disk-floor guard.
set -u
T=/srv/project/_audit_ud1_w2_pending_20261204T0237Z
E="$T/evidence/audit-ud1-gl-lock-20261204/continuation"
OLD=/srv/project/_audit_evidence_ud1_gl_pair_20261203T2132Z
J=/srv/project/_audit_evidence_ud1_gl_pair_20261203T2310Z
I=/srv/project/_audit_evidence_ud1_gl_pair_20261203T2320Z
D=/srv/project/_audit_evidence_ud1_gl_journal_fields_20261204T0230Z
B=/srv/project/_audit_evidence_ud1_gl_lock_resume_20261204T0640Z
G=/srv/project/apple-virgl-wt-cursor-frame0/evidence/runs/ud-qmac-qdevhost-20261203/tools/qdev-gate.sh
export UNIQVGPU_QMETAL_SRC="$OLD/qmetal-68a4f64c0"
export UNIQVGPU_REF_BIN_DIR="$OLD/base-41f53da/bin"
export PYTHONDONTWRITEBYTECODE=1 TMPDIR="$B/tmp"
mkdir -p "$TMPDIR" "$E/wrapper"
cd "$T" || exit 2
failure=0
run() {
  name=$1; shift
  "$@" > "$E/$name.log" 2>&1
  rc=$?
  printf '%s rc=%s\n' "$name" "$rc"
  [ "$rc" -eq 0 ] || failure=1
}
run journal "$J/test-gl-journal-v2"
run dry-recovery "$D/test-gl-dry-recover-v2"
run installer-interface "$I/test-gl-installer-interface" "$I/old-install-gpu-bundle.sh" "$I/b2-install-gpu-bundle.sh"
run wrapper "$G" "$T" "$E/wrapper" py:tests/uniq-vgpu/test_guest_gl_bundle.py
exit "$failure"
