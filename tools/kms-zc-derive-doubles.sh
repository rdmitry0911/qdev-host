#!/bin/sh
# Test-only derivation from the established native cursor DRM doubles.
# Add observable RmFB/SetCrtc counters and assign distinct FB object IDs to
# repeated AddFB2 calls against one GEM handle, as the DRM object model does.
set -eu
input_file=$1
output_file=$2
python3 - "$input_file" "$output_file" <<'PY'
import sys
from pathlib import Path
text = Path(sys.argv[1]).read_text()
changes = [
    ('int t_drmModeRmFB(int fd, uint32_t id) { if (id && id == T.scan_fb) T.scan_fb = 0; return 0; }',
     'int t_drmModeRmFB(int fd, uint32_t id) { if (id && id == T.scan_fb) { T.scan_fb = 0; z_dark++; } return 0; }'),
    ('int t_drmModeSetCrtc(int fd, uint32_t crtc, uint32_t fb, uint32_t x, uint32_t y, uint32_t *conn, int n, drmModeModeInfoPtr m)\n{',
     'int t_drmModeSetCrtc(int fd, uint32_t crtc, uint32_t fb, uint32_t x, uint32_t y, uint32_t *conn, int n, drmModeModeInfoPtr m)\n{ if (fb) z_setcrtc_fb++;'),
    ('*id = 2000 + bo[0];', '*id = 2000 + z_next_fb++; z_handle_for_fb[*id - 2000] = bo[0];'),
    ('int main(int argc, char **argv)', 'int kms_cursor_test_main(int argc, char **argv)'),
]
for old, new in changes:
    if text.count(old) != 1:
        raise SystemExit('fixture derivation: expected exactly one matching entry')
    text = text.replace(old, new, 1)
Path(sys.argv[2]).write_text(text)
PY
