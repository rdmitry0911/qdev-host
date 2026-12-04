#!/bin/bash
set -u
E=/srv/project/_audit_ud1_w2_pending_20261204T0237Z/evidence/audit-ud1-gl-lock-20261204/continuation
exec ssh -T -o BatchMode=yes -o ConnectTimeout=5 dima@10.7.6.112 \
  'flock -n /tmp/apple-virgl-warm-build-guest.lock timeout --signal=TERM --kill-after=3s 25s ssh -T -i ~/.ssh/aiam_apple_virgl_devops -o BatchMode=yes -o ConnectTimeout=5 -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -p 2224 devops@127.0.0.1 /bin/bash -s' \
  < "$E/darwin-manual-commands.sh"
