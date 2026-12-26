#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# postinstall of uniq-vgpu-gpumon-*.pkg: start the broker LaunchDaemon, then the menu LaunchAgent in every logged-in GUI
# session (fast user switching keeps several); users who log in later get the agent from launchd.
AGENT=/Library/LaunchAgents/org.uniq-vgpu.gpumon.plist
DAEMON=/Library/LaunchDaemons/org.uniq-vgpu.gpumond.plist
LABEL=org.uniq-vgpu.gpumon
DLABEL=org.uniq-vgpu.gpumond
chown root:wheel "$AGENT" "$DAEMON" && chmod 644 "$AGENT" "$DAEMON"
sessions=$(ps -axo uid=,comm= | awk '$2 ~ /loginwindow$/ && $1 != 0 {print $1}' | sort -u)
for u in $sessions; do launchctl bootout "gui/$u/$LABEL" 2>/dev/null || true; done
launchctl bootout "system/$DLABEL" 2>/dev/null || true
for i in 1 2 3 4 5; do launchctl bootstrap system "$DAEMON" 2>/dev/null && break; sleep 1; done
for u in $sessions; do
    for i in 1 2 3 4 5; do launchctl bootstrap "gui/$u" "$AGENT" 2>/dev/null && break; sleep 1; done
done
exit 0
