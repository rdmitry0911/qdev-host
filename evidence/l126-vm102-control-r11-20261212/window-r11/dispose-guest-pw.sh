#!/bin/bash
# dispose-guest-pw.sh - L126: the guest.pw disposal at the seq exit, as a reviewed script (owner rule 2026-12-12, AGENTS.md
# main d15d4b62dc: no deletion command is typed in a tool call; protocol deletions run inside the reviewed script for that
# step, as a file: ssh root@10.90.10.55 bash -s < dispose-guest-pw.sh).  Rule source: ruling 073704Z part A ("Shred
# guest.pw after exit.done or after a confirmed VM 102 halt on a partial exit"; a ghalt FALLBACK rc 0 alone keeps
# custody) and 032958Z condition 2 ("shred at exit").  This script covers the exit.done case only; a partial exit stays
# with the coordinator.  Never reads, prints or copies the file; stat only.  Exit 0 done; 3 refused (nothing changed);
# 4 the disposal failed or the file is still there.
set -u
K=/root/uvg/l126; F=$K/guest.pw
echo "DISPOSE-GUEST-PW $(date -u +%FT%TZ) on $(hostname)"
[ -e "$K/phase/exit.done" ] || { echo "REFUSE: no $K/phase/exit.done (the seq exit has not completed); custody kept"; exit 3; }
echo "  exit.done: [$(head -c 120 "$K/phase/exit.done")]"
[ -e "$F" ] || { echo "  $F: already absent (nothing to do)"; echo "END rc=0"; exit 0; }
[ -f "$F" ] && [ ! -L "$F" ] || { echo "REFUSE: $F is not a regular file ($(stat -c %F "$F" 2>&1)); custody kept"; exit 3; }
echo "  before (stat only): $(stat -c '%F %a %U:%G %s B' "$F")"
shred -u -- "$F"; r=$?
[ $r = 0 ] && [ ! -e "$F" ] || { echo "FAIL: shred rc=$r; $(stat -c %n "$F" 2>&1)"; exit 4; }
echo "  shred -u rc=0; after: $(stat -c %n "$F" 2>&1)"
echo "END $(date -u +%FT%TZ) rc=0"
