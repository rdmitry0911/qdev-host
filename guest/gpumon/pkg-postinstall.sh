#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# postinstall of uniq-vgpu-gpumon-*.pkg: start the LaunchAgent for the logged-in user (others get it at their next login).
AGENT=/Library/LaunchAgents/org.uniq-vgpu.gpumon.plist
LABEL=org.uniq-vgpu.gpumon
chown root:wheel "$AGENT" && chmod 644 "$AGENT"
user=$(stat -f %u /dev/console)
if [ -n "$user" ] && [ "$user" != 0 ]; then
    launchctl bootout "gui/$user/$LABEL" 2>/dev/null || true
    for i in 1 2 3 4 5; do launchctl bootstrap "gui/$user" "$AGENT" 2>/dev/null && break; sleep 1; done
fi
exit 0
