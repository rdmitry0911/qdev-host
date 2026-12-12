#!/bin/bash
# l126-seq.sh R11 - lane L126 (2026-12-11): the literal command sequence of the bounded VM 102 stock-0xeeee INTx control
# (B'' runtime part 1), A/B/A/B of SMOKE-28 (A, 776416db) and the main-built B package (4c1c4dd1, qdev-host 3188f8e).
# R11 (coordinator 2026-12-11, after the R9 window's exit: ACPI expired after 90 s, hard stop, PENDING BOOT CHECK; the
#   R10 text below is kept): the clean in-guest halt before each later restart, ported from L117's ruled iso-halt
#   (l117-icons-arm.sh R5o f4e89092 lines 850-917; ruling 164137Z, R5l).  `halt` (arm mode, before the B1/A2/B2
#   restart; exit mode, before the exit's guarded stop): the running boot must be the current arm's checked boot (its
#   BOOT PASS line; exit mode: else its sampled boot, else gx id's authenticated boot - the R10 window's A1 STOPped at
#   tboot after gx id, and its exit had to take the ACPI/hard-stop path), checked inside the same guest call that schedules
#   `/sbin/shutdown -h now` through `sudo -S` with $K/guest.pw on stdin (root 0600, placed by the coordinator/osxpve;
#   never read, printed or written by this sequence otherwise); VM 102 stopped (<= HALT_S), 102-gpu0r gone and
#   qmeventd's cleanup since the request (<= HSETTLE_S), then the controller's observation-only `halted EPOCH` (AppleVirgl
#   main 0278973b9e, l125-stand.sh e13fa4c1, ruled with L117 R5l) re-stages 102 absent: CLEAN, and the next restart
#   takes its stopped branch (stop record "not submitted", hard-stop no, no pre-read).  FALLBACK (rc 0, recorded): R9's
#   path unchanged (pre-read, ACPI request, qm stop at its expiry, hard-stop yes).  STOP: arm mode, another boot or
#   another host key; both modes, VM 102 stopped but not re-stageable.  Budget: XC_HALT in the exit plan and in the
#   B1/A2/B2 arm gate.  C4 (R10 window STOP, MEASUREMENT_HARNESS): the boot-wide/final "Host command timeout" query
#   excludes `log show`'s own invocation record (G_TFINAL), and the monitor drops exactly that record and counts only
#   process-kernel compact entries (any other body line fails closed).
#   Consultation 2026-12-11 (CONSULT-R11-HARNESS-20261211.md, coordinator decisions): H2 drv admits exactly one
#   dev.uniqvgpu.armgl record (VM 102's ESP config), pinned by A1 (version + UUID) for the later arms, and records (does
#   not gate) the ESP's anisette kext org.applevirgl.VmmHideAnisette 0.1.0 (its UUID pinned by A1); any other
#   uniq-vgpu/virgl/Graft line fails; H3 a recorded
#   user-activity wake (gx uwake) before each Burst's and pre-Sleep capture's ON read; H5 the positive control is
#   IOSurfaceRoot's per-boot kernel line (PRED_LINE); P0: A1's boot runs the pre-measurement checks (drv pin, pred, and
#   cycle 0 = one forced display sleep and recorded wake with OFF/ON gates and a 90 s record-only re-sleep watch) -
#   cycle 0 runs in every arm so the arms stay alike; H7 errlog bounded by --end; H8 monitor STOP on listeners != 0;
#   H9 gx rt re-reads the boot identity at each wake; H11 tool digest + defaults/head/cut/shasum; the halt falls back at
#   once when the guest's reply is complete without the scheduled line (a refused sudo).
#   REWORK 020817Z (R11 refile): F1 a live Display1 viewer (listeners != 0 after readiness) is a panel positive: the
#   monitor writes the durable PANEL.STOP latch before MON.STOP, so `exit` refuses and the controller refuses every
#   mutating op (no ghalt, no controller stop, no release; recovery is the coordinator's); other monitor STOPs keep the
#   ordinary guarded exit.  F2 cycle 0 ends with `gx rt 0` (the bounded authenticated boot read) in every arm, before
#   the first uwake and phase mark: positive cycle-0 display/journal evidence on another guest boot is a STOP there.
#   REWORK 031607Z: the monitor takes a reply's viewer field before that reply's C1/C2a/unusable-stats returns, so one
#   reply carrying a viewer and an INTx STOP is the panel STOP (the host error kept in the reason; MON.STOP starts with
#   the viewer text this sequence's fallback guard reads).
# R10 (R9 window attempt 2, arm A1 STOP 2026-12-11T22:46:02Z, MEASUREMENT_HARNESS; everything else is R9's ruled text):
#   C1  the route marker is evidence the pinned plugins always emit, from the bound PID (c1chk): its INTx-only init line
#       "intx_init OK, INTA# level (irq=intx, no MSI capability)" (uniq-vgpu.c ea1ad23 l.3598 / 3188f8e l.3678) and >= 1
#       "raise_irq #N: intx asserts=" (ea1ad23 l.723 / 3188f8e l.739, the first 10 raises always logged), plus ready.json:
#       this PID, the watcher's INTID = the expected INTID, a heartbeat with intx_fail_total=0 intx_fail_open=0.  R9's
#       one-shot "irq: the client now triggers intx" is printed only when the raise path sees the trigger index change
#       (uniq-vgpu.c ea1ad23 l.700-715); the trigger/unmask paths record the index silently (pvg-intx.c l.193, l.272), so
#       the line is not guaranteed (A1's boot journal: the init line, raise_irq #1.., no route line).
# R9 answers REWORK AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261211T202703Z (narrow; R8 text below kept):
#   F1  (with the monitor's absolute rule at the first bracketing poll) a phase mark's display read that fails or is
#       cut is a STOP before the next step: the workload never continues past a mark without its display state.
#   F2  gx dset reads the complete registry values: ioreg -w0, every "IOConsoleUsers" and "IOConsoleLocked" line, no
#       head/cut; the lock witness is L117's lockparse/lockstate, copied byte-identically (l117-icons-arm.sh 1c747968,
#       lines 157-229; coordinator 2026-12-11); the monitor's `dset` takes lockstate's decision field (screen_locked).
#       The same read records loginwindow's autoLoginUserScreenLocked as an observation (not a gate).
#   F3  (monitor) `score` records the sleep/wake receipts this sequence writes (sleep<c>-frame/-edge,
#       wake<c>-pre-frame/-edge); a missing or failed receipt is unresolved, never credit.
# R8 = an addendum to ALLOW_RUNTIME AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261211T185927Z (R7 text below kept), for the
# L117 R5m A1 facts: the woken display shows the (animated) lock screen and re-sleeps ~30 s after a wake.
#   (a) sleep evidence = the bound endpoint OFF + the bound qdev-host's journal asleep edge after the sleep call; a
#       fresh capture during the sleep is a STOP (the display did not sleep).  The wake gate = the endpoint ON, a fresh
#       valid capture and the journal awake edge after the wake call; no image comparison.  (R11, consultation H3: this
#       note was wrong - after a forced sleep the woken display may re-sleep ~30 s later (L117 R5m A1), and cycle 2's
#       ON gates come > 60 s after wake 1.  R11 puts a recorded user-activity wake (gx uwake, caffeinate -u -t 2) before
#       each Burst's and each pre-Sleep capture's display-ON read, in both cycles and every arm, unconditionally.)
#   (b) the owner's VM 102 guest settings (coordinator 2026-12-11, applied persistently by L117 R5n): idle display
#       sleep off (pmset displaysleep 0, screen-saver idleTime 0) and screen lock off for dima.  Each arm's boot reads
#       them before any workload (gx dset: L117 R5n's SETREAD, pmset -g, -currentHost idleTime, ioreg IOConsoleUsers);
#       missing or unread settings are a STOP before the arm's workload (S0 cannot read the stopped guest).  The display
#       before each burst and each pre-sleep capture is then a check (the endpoint ON, else STOP), no guest action: R7's
#       dwake is gone; the forced sleep (displaysleepnow) and the recorded wake (caffeinate -u -t 5) stay.
#   (c) (monitor) C2a's relative rule only for a steady display, against an A phase with the same steady state.
#   (d) (monitor) a repeated asleep message (", already asleep") is no display edge.
# R7 answers REWORK AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261211T174006Z findings 1-2 (narrow; R6 text below kept):
#   F1  the watcher cleanup records ONE checked disposition per cleanup (watch-stop.txt: DISARMED | FIRED_TERMINAL |
#       FIRED_PARTIAL | UNCONFIRMED | ENDED); the drain waits for the COMPLETE terminal (TRIGGERED's full line and the
#       "snapshot done" log line; an empty or partial TRIGGERED is partial); the arm gate (wgate) credits only
#       DISARMED with no trigger artifact of any kind (a logged TRIGGER line included) and its STOP carries the
#       disposition; the triage inventory (wsnap) runs for any trigger artifact or non-DISARMED disposition; the
#       monitor's score and final read the same disposition.
#   F2  (monitor) an UNKNOWN / UNATTRIBUTED / UNJOINED obligation entry is a refusal of the next S0 in either handoff,
#       whatever other restart IDs its line names; the coordinator reconciles both handoffs first.
#   W   the listener-free VM 102 display sleeps ~50 s after boot (L117 R5l): before each pre-sleep capture a recorded
#       wake (gx dwake: the reviewed caffeinate -u -t 5, discriminator ruling 174200Z, receipt
#       display-wake-discriminator.txt 1143ae97: wake observed) and the endpoint ON; the wake capture also checks ON
#       first; every phase mark records the endpoint's display state (C3 compares phases with equal states only).
# R6 answers REWORK AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261211T163246Z findings 1-4 (narrow; R5 text below kept):
#   F1  the owned watcher is quiesced before it is stopped: SIGSTOP (every thread stopped: it cannot fire), then its
#       fired state is read; not fired = DISARMED and stopped; fired = SIGCONT and a bounded, charged drain for
#       TRIGGERED (partial kept); the result is recorded (watch-stop.txt).  Ownership cleanup does this first, at the
#       arm end and in triage (the R5 pre-own drain is folded into it).
#   F2  the arm restart's budget is computed at submission (after the pre-submit tuple check), refused before the call
#       when its minimum does not fit; the exit's publications and restoration record run inside the plan's
#       remaining-step reserve (avail); triage runs ownership cleanup and the pending record before the optional
#       snapshot record; the exit refusals use the deadline-aware record once (no direct facts).
#   F3  the inherited obligation is discharged only by A1's exact receipt line read back from BOTH handoffs; until then
#       every publication carries its RIDs and pre-stop boots (bootuuid=); a restart join records its pre-stop boot as
#       bootuuid=; an unreadable S0 pending record after a claim publishes a fail-closed UNKNOWN obligation.
#   F4  (monitor) pending compares the prior boot identities across both handoffs; bootpass binds the console, disk-log
#       window and C4 observations to the authenticated boot (guest-id) and refuses an A1 boot equal to a prior
#       pre-stop boot; tboot/tfinal read the boot epoch and UUID with their cutoff.
# R5 answers REWORK AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261211T123856Z findings 1-6 (narrow; R4 text below kept):
#   F1  the live guest probe is dropped (C4 = tboot + tfinal); the monitor is a session leader (setsid) and monreap
#       reaps its whole session (journal follower included) after any end, SIGKILL included; the Finder burst has an
#       in-guest alarm bound; a trigger between MON.END and ownership cleanup is drained before the watcher stops.
#   F2  a step's cap includes its teardown (producer CAP-KG, killsess <= KG, no second unbounded wait); a survivor is
#       recorded and keeps the claim; monkill, the snapshot record, the handoff publication and the restoration are
#       bounded steps; facts/mf-show only inside the deadline; STOP/refusal records print the observed claim state
#       (KEPT / RELEASED); a retry after a release that took effect does only the records.
#   F3  (monitor final) C3 pools only valid phases with exposure ok.
#   F4  before each arm restart, the writable tuple is re-resolved and compared with S0 (tuple-pin --against).
#   F5  the L117 R5f join (comparison rc, RID-bound terminal, ACPI wording, verdict last); the disk log qualifies
#       every class against the reviewed VM 102 list (reload class only after a joined hard stop); a ONE-line BOOT
#       PASS terminal (monitor bootpass) bound to boot, join and records is the only boot-check credit.
#   F6  tboot/tfinal: cutoff after the authenticated boot epoch and after the prior cutoff; captured stderr checked.
# R4 answers REWORK AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261211T110108Z findings 1-6:
#   F1  a cancellable step ends at once on MON.STOP OR on the death of the bound monitor; every step runs in its own
#       session and a killed step is reaped by SESSION (GNU timeout's own process group, a controller's bounded
#       producer and gssh's ssh included: gssh uses timeout --foreground); boot/end journal collection and ownership
#       cleanup are steps; triage gives a fired owned watcher a budgeted window to publish its snapshot (partial ones
#       kept), then stops the recorded invocation; MON.END is acknowledged by the monitor only after its final checks.
#   F2  the monitor latches a C2a violation seen at a phase's bracketing poll; `score` (rc 4 on a violation) runs only
#       after ownstop, the trigger check and state 104; `final` counts C3 over completed, unlatched arms only.
#   F3  one deadline (written BEFORE lock-take) and three reserves: work steps are cut at deadline - exit reserve -
#       triage reserve; triage's items are cut at deadline - exit reserve (evidence yields first, ownership cleanup and
#       the handoff publication keep their caps); every exit step starts only while the caps of all exit steps after
#       it fit before the deadline.  A live claim without claim.done (lock-take wrote it, then failed) is recovered by
#       `exit`; the exit always reloads and verifies the loaded 102 unit after a units rollback (also on a retry);
#       PANEL.STOP or 104 drift keeps the claim and writes the remaining recovery work.
#   F4  disks by full path, readconfig stanzas, scope C writes and the hook chain (monitor tuple-pin); drv/irqs/ready on
#       the filed F5 tuple (UUIDs, <0x25 1> shared, host INTID 37).
#   F5  ported from L117 R5e (l117-icons-seq.sh rstep/pubpend/restored, l117-icons-arm.sh iso-gstate): every controller
#       restart is joined to the sole restart dir it created, with the pre-stop console observation, its stop/shutdown
#       receipts and the shared outputs; the prior L117 pending boot check (both STAND-STATE files, read at S0) and every
#       L126 restart are discharged by the next boot's console/clock/disk-log witnesses before workload; the exit's
#       hard-stop obligation is published into both handoffs.  A boot-wide timeout query precedes workload (the settle
#       is covered retroactively) and the final one is the credited cutoff, before MON.END.
#   F6  the authenticated ssh round trip itself is timed inside gssh and gated at RT_MAX_MS; the fence is recorded apart.
# R3 answered REWORK AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261211T092719Z findings 1-6 (R2 answered 090141Z).  Structure and
# the S0/hold order are L117's reviewed sequence (l117-icons-seq.sh, s0/s1/cutover/exit); guest ssh is L117 R4's pinned
# gssh (l117-icons-arm.sh, R4 finding 3).
#   * Controller: AppleVirgl main 36e3bb49fa evidence/runs/l125-hdmi-display1-stand/l125-stand.sh (the merged ACPI-stop
#     successor) and its l125-procinv.py, copied to $K/bin and bound by full SHA-256 constants below; re-verified before
#     every controller call and every step.  R7: staged from 36e3bb49fa exactly (`git show 36e3bb49fa:<path>`), not
#     from AppleVirgl main 0278973b, whose l125-stand.sh (e13fa4c1, L117's `halted EPOCH`) S0 refuses by CTL_SHA.  `ctl` dispatches only the ops this sequence uses.
#   * Ownership (finding 1).  This lane starts exactly two kinds of units, each with a per-arm name and RuntimeMaxSec, and
#     records each launch's InvocationID under the arm (own-watch, own-serial); STOP and cleanup stop only a recorded
#     invocation that is still the unit's current one.  The shared intx-watch-102 is never started or stopped: found at
#     S0 it is a conflict and S0 ends in read-only triage.  The arm monitor is this sequence's own child (exact PID).
#   * Budget (finding 1; R4 F3).  The deadline is written (write-once) right BEFORE lock-take.  Before the exit phase
#     every step's cap is min(its own cap, deadline - EXIT_RESERVE_S - TRIAGE_RESERVE_S - now): a step that would eat
#     a reserve is cut and latched; triage keeps EXIT_RESERVE_S; the exit's steps keep the caps of the exit steps after
#     them (XPLAN).  Restart budgets are passed as RESTART_S.
#   * STOP (findings 1, 2; R4 F1).  A failed step, a cap, a budget overrun, the arm monitor's MON.STOP or its death
#     (polled every 0.25 s; a guest or evidence step in flight is cancelled with its whole session) -> the durable latch
#     L126.STOP, then triage (bounded, see triage()): the monitor ended, a fired watcher's snapshot window, the
#     recorded invocations stopped, the pending-boot handoff, the bound PID's journal, read-only controller facts
#     (state 104 only once 104 is pinned: it latches without a pin).  The claim is kept.  The exit phase runs after an
#     L126.STOP when the controller is clear; PANEL.STOP or 104 drift keeps the claim for the coordinator.
#   * Guest access (finding 4).  Only gssh: ssh -F /dev/null with StrictHostKeyChecking=yes against the window file
#     $K/guest.known_hosts, pinned at S0 from the coordinator's GUEST_HOSTKEY whose fingerprint must be GUEST_FP; the
#     presented key is compared at every arm (keyseen); the guest payload is delimited by L126-BEGIN/L126-END lines
#     with the guest command's own rc; every parser reads only the lines between them.
# Usage (laptop, root, one phase at a time, each after the previous phase's record was read):
#   l126-seq.sh s0 | s1 | cutover | arm A1|B1|A2|B2 | exit | final     SEQ_DRY=1 prints a phase's commands, runs nothing
#   l126-seq.sh ctl OP ARGS...      the checked controller dispatch;   l126-seq.sh gx NAME [ARG...]   one guest action
set -uo pipefail
PH=${1:-}; ARG=${2:-}
# ==== host constants: the offline doubles substitute this block and nothing else ====
K=/root/uvg/l126
CTL_SHA=e13fa4c160f2b680331163d42c096ff915899cfdc5e23dc9c04c442a5a4bfbe9   # AppleVirgl main 0278973b9e l125-stand.sh (S102 R3: + halted)
INV_SHA=f0bd97456307dcf080e4217f987cce9915173385b9a93df95fa139817f2e6db1   # its l125-procinv.py
MON_SHA=bdccef93c0bf7727947749517038f00a2e462dd0c692e6ca2a0897bff633b2a9   # l126-mon.py R11c (addendum 4 + addendum 5 (a))
WATCH=/root/uvg/intx-watch/intx-watch.py
WATCH_SHA=06d5d2b5aceeccf74ff3a29d8ad4d3eeb60e3ba2a0c26c73c3ce402c7e4d4931   # apple-virgl main scripts/stand/intx-watch
LANED=/root/gl-arm64-lane; UST=/root/uvg/STAND-STATE.txt; FLOCKF=/root/uvg/.stand-102.lock
DD=/etc/systemd/system/qdev-host-device@102-gpu0r.service.d; DD104=/etc/systemd/system/qdev-host-device@104-gpu0r.service.d
ENV102=/etc/qdev-host/units/102-gpu0r.env; ENV104=/etc/qdev-host/units/104-gpu0r.env; CONF102=/etc/pve/qemu-server/102.conf
SEATCONF=/etc/v-aux/seat.conf; PANELCTL=/usr/local/bin/qdev-panelctl; OWNERF=/run/qdev-host/display-owner
C102=/run/qdev-host/102-gpu0r/control.sock; QSERIAL=/var/run/qemu-server/102.serial0
OPT=/opt/uniq-vgpu; TARDA=/root/uvg/l125-in; TARDB=/root/uvg/l126-in
GKEY=/root/.ssh/osxpve_ed25519; GIP=10.99.0.131; GUSER=dima; GBR=vmbr1
WINDOW_S=10500; ARM_NEED_S=1800; EXIT_RESERVE_S=2440; TRIAGE_RESERVE_S=540; RESTART_MIN_S=600; EXIT_RESTART_S=700; EXIT_RESTART_MIN_S=480
# R11: the in-guest halt's bounds (L117 R5l: VM 102 stopped <= HALT_S after the request, 102-gpu0r gone and qmeventd's
# cleanup <= HSETTLE_S after that) and its step cap (scan 15 + guest call 35 + 120 + 60 + one journal read 30 + the
# controller's halted 125 + the step's teardown reserve)
HALT_S=120; HSETTLE_S=60; XC_HALT=400; PWOWNER=root
# R4 F3: the cap of every exit step (the measured reserve of each remaining exit phase; EXIT_RESERVE_S >= their sum)
XC_OWN=100; XC_SHOW=20; XC_STATE=150; XC_PRE=60; XC_KILL=60; XC_PUB=10; XC_TERM=30; XC_INV=120; XC_MF=30; XC_RB=120
XC_RELOAD=60; XC_UNIT=20; XC_PIN=30; XC_CHECK=20; XC_REL=60; XC_REC=10
# R4 F1/F3: triage items (TRIAGE_RESERVE_S >= their sum); SNAP = a fired owned watcher's snapshot window
TC_MON=20; TC_SNAP=60; TC_OWN=100; TC_PUB=10; TC_JC=60; TC_SHOW=20; TC_INV=120; TC_STATE=150
PH_BURST=70; PH_IDLE=120; PH_SLEEP=240; PH_POST=60; SETTLE_S=60; SLEEP_WAIT_S=10; WAKE_WAIT_S=5; BURST_S=60; READY_S=200
# R11c addendum 5 (c1): PH_SLEEP 110 -> 240 s.  Asleep, the raises come in sparse bursts (4-6 samples, 28-49 s apart);
# R11b A1's 110 s sleep phases held dN 720 and 540 against MIN_N 600 (sleep2 unscored); the gate itself is unchanged
C0_GAP_S=20; C0_WATCH_S=90     # R11 cycle 0: asleep -> wake gap; the record-only re-sleep watch after wake 0
RT_MAX_MS=10000; INTID_EXP=37
# R4 F4: VM 102's scope C inputs (L117 scope-C capture R5E 2026-12-11T10:55Z: hookscript, qdevctl, 102.json, images dir)
VMDIR=/var/lib/vz/images/102; VMJSON=/etc/qdev-host/vms/102.json; QDEVCTL=/usr/sbin/qdevctl; HOOK_VOL=local:snippets/qdev-host-hook.pl
HOOK_SHA=91c19acddf12af754457f11802c93e830319cf5b6ea7f6257d692e845757629b; QDEVCTL_SHA=3d9f27c73ac588eced6e6aca50c422598a6a580b347aaa37d3f73cc3dd6b875d
# R5 (coordinator 15:15Z/15:19Z): VM 102 after its config change (memory 12288 -> 8192 = 102.conf f9d2b457..., the
# coordinator's CONF102_S0 parameter; ESP kernelcache 42270349..., VM 104's kernel 40AB8DEA).  Readconfig contents pinned
# at S0: tb/102.cfg unchanged (constant); mem/102.cfg is rewritten by qdev-host at start, so its value is the
# coordinator's RCMEM_S0 parameter (final after osx-over-proxmox's boot check)
RC_TB=/var/lib/qdev-host/tb/102.cfg=6eacdfe6915f534b4f204d0ac479059b8c5866c4feba7c4e40d52c35a7ef409d; RC_MEM=/var/lib/qdev-host/mem/102.cfg
# the earlier clearing of a prior RID the S0 pending line still names (coordinator 2026-12-11, cited in A1's receipt)
PRIOR_CLEARED="restart-20261211T122242Z-1115506 cleared by the coordinator's 2026-12-11T12:34:50Z obligation-1 CLEARED line"
FIND_ROOT=/; CALLER_DIRS="/usr/local/bin /usr/local/sbin /usr/lib/uniq-vgpu /usr/libexec /usr/lib/systemd/system /etc/systemd /etc/udev /lib/udev/rules.d"
CALLER_GLOB="/root/uvg/*.sh"
MON_X=""
PKGN_A=main-package-UNIQVGPU-ARM64-qdevea1ad23-qmetal971c11d5b-air5979063-avfa4c6236e-bridge3BA662C3-SMOKE-28
PKGN_B=main-package-UNIQVGPU-ARM64-qdev3188f8e-qmetal4bb0eab1f-airf10ea3a-av64b27456b-bridge3BA662C3-SMOKE-28
TAR_A=$TARDA/$PKGN_A.tar.zst; SHA_A=776416db37836a0b5009e6098cfe1c4e97e0fa76224bd30bf87a1688d2e9be80
TAR_B=$TARDB/$PKGN_B.tar.zst; SHA_B=4c1c4dd1dfa286d18af63300fa8940c588c4cc6c0ab133755485f5d947aeb014
P_A=$OPT/$PKGN_A; P_B=$OPT/$PKGN_B
TMPL=af093045026c7ee7c0a15fd46916be3595de63d23390abd17db5913e8caf976b                 # qdev/units/qdev-host-disp@.service (A = B)
QDEV_A=d4bfa4a8885cfdeb9be76477e8a3088e00ca39c514447dfd7d1f2d2ee8b9d3dd; QDEV_B=5c768501b9098cd7e8577a120128c27b2160416b168ee32e9be88adbd6941074
CLIENT28=481d0ac1132a070f65a1eb09ddf1b2cb3075449d5148acfa37d284012b7a5ff8              # A's qdev-panelctl: the one status client of all arms
MEM_A="qdev/qdev-host=$QDEV_A qdev/plugins/uniq-vgpu.so=2f52fc1084c2568301c0674e8a9f8c1b9d0b114a7ef30066ec0b14be0aea4e85 qdev/qdev-disp=f3b8ebab1076a1b179c94b475ba16b06e9020698b3bcbde1aaf68442dc090055 qdev/qdev-panelctl=$CLIENT28 qdev/units/qdev-host-disp@.service=$TMPL"
MEM_B="qdev/qdev-host=$QDEV_B qdev/plugins/uniq-vgpu.so=9fdcdb2d4ffc19b94ab5910876f374aceb35f731303c4d7e1ad16b140d3a16e4 qdev/qdev-disp=7fde52b268dfde79fee1c235eda24d932c1e3dfc2074083bdf35ead2a5f770d3 qdev/qdev-panelctl=e800b027e078e5f0d1174df9a0889bad0a6028de08ad2294edf2a98d765fe612 qdev/units/qdev-host-disp@.service=$TMPL"
# ==== end host constants ====
SELF=$K/bin/l126-seq.sh; CTLP=$K/bin/l125-stand.sh; INVP=$K/bin/l125-procinv.py; MON=$K/bin/l126-mon.py
D63=$DD/63-l125-vm102-displays.conf; D62=$DD/62-l125-vm102-smoke22.conf
U102=qdev-host-device@102-gpu0r; U103=qdev-host-device@103-gpu0r
SEQLOG=$K/seq.log; ISTOP=$K/L126.STOP; PSTOP=$K/PANEL.STOP; PD=$K/phase; DL=$PD/deadline; AD=$K/arms
SS1=$LANED/STAND-STATE.txt; SS2=$UST                     # the two stand handoffs (the controller's lane file and uvg's)
# R4 F3: the reserves must cover the caps they stand for (a configuration error refuses every phase)
# the exit plan (step:cap, in order); an exit step's budget keeps the caps of every step after it (xat sets XREM)
XPLAN="own:$XC_OWN show:$XC_SHOW s104a:$XC_STATE halt:$XC_HALT pre:$XC_PRE restart:$(( EXIT_RESTART_S + XC_KILL )) pub:$XC_PUB term:$XC_TERM inv:$XC_INV mf:$XC_MF rb-units:$XC_RB rb-client:$XC_RB rb-seat:$XC_RB reload:$XC_RELOAD unit:$XC_UNIT pin:$XC_PIN s104b:$XC_STATE check:$XC_CHECK restored:$XC_PUB release:$XC_REL ust:$XC_REC mark:$XC_REC"
XSUM=0; for e in $XPLAN; do XSUM=$(( XSUM + ${e#*:} )); done
TSUM=$(( TC_MON + TC_SNAP + TC_OWN + TC_PUB + TC_JC + TC_SHOW + TC_INV + TC_STATE ))
[ "$EXIT_RESERVE_S" -ge "$XSUM" ] && [ "$TRIAGE_RESERVE_S" -ge "$TSUM" ] || { echo "CONFIG: EXIT_RESERVE_S $EXIT_RESERVE_S < $XSUM or TRIAGE_RESERVE_S $TRIAGE_RESERVE_S < $TSUM"; exit 2; }
KH=$K/guest.known_hosts; KP=$K/guest.hostkey.pin; GID=$K/guest.id; PWF=$K/guest.pw   # R11: guest.pw only as sudo's stdin
CTL_OPS="stop-show state inventory holders s0-units s0-pin104 s0-pin102 seat-pin pin-client precheck lock-take lock-release run-new stage seat-hold drain mk-gpu0r-dropin mf-put mf-rm mf-show mf-rollback daemon-reload restart shot halted"
BUDGET=none; A=""; MPID=""; MSTART=""; MONF=""; PID=""; PSTART=""; QPID=""; QSTART=""; LASTJOIN=""; INFLIGHT=""; XREM=0; XCUR=""; XPUB=""
DRY=${SEQ_DRY:-0}

# ---- guest commands (fixed text; only a validated epoch or a cycle number is substituted) --------------------------------
read -r -d '' G_ID <<'G'
b=$(/usr/bin/sw_vers -buildVersion) || exit 11
u=$(/usr/sbin/sysctl -n kern.bootsessionuuid) || exit 12
t=$(/usr/sbin/sysctl -n kern.boottime) || exit 13
i=$(/sbin/ifconfig -a) || exit 14
printf 'BUILD=%s\nBOOTUUID=%s\nBOOTTIME=%s\n' "$b" "$u" "$t"
printf '%s\n' "$i" | /usr/bin/grep -E '^[[:space:]]+ether '
G
G_DRV='/usr/bin/kmutil showloaded --list-only 2>&1'
G_IRQGFX='/usr/sbin/ioreg -p IOService -w0 -l -r -n gfx -d 2'
G_IRQMAP='/usr/sbin/ioreg -p IOService -w0 -l -r -n iosurface-mapper -d 2'
G_TOOLS='/usr/bin/shasum -a 256 /usr/bin/osascript /usr/bin/pmset /usr/bin/caffeinate /usr/bin/log /bin/date /usr/bin/find /usr/bin/grep /usr/sbin/ioreg /usr/bin/kmutil /usr/sbin/sysctl /sbin/ifconfig /usr/bin/sw_vers /usr/bin/true /usr/bin/stat /usr/sbin/scutil /usr/bin/pgrep /usr/bin/who /usr/bin/sed /usr/bin/awk /usr/bin/wc /usr/bin/tr /usr/bin/perl /usr/bin/defaults /usr/bin/head /usr/bin/cut /usr/bin/shasum'   # R11 (H11): + G_DSET's readers and shasum
# R4 F5: the console witness, boot identity and guest clock in one read (L117 R5e iso-gstate's GSTATE, absolute paths)
read -r -d '' G_GSTATE <<'G'
c=$(/usr/bin/stat -f%Su /dev/console); echo "console=$c"; echo "boot=$(/usr/sbin/sysctl -n kern.boottime | /usr/bin/sed -n 's/^{ sec = \([0-9]*\),.*/\1/p')"; echo "bootuuid=$(/usr/sbin/sysctl -n kern.bootsessionuuid)"; echo "now=$(/bin/date +%s)"; s=$(printf 'show State:/Users/ConsoleUser\n' | /usr/sbin/scutil); printf '%s\n' "$s" | /usr/bin/sed -n -E 's/^ *(Name|kCGSSessionUserNameKey|kCGSSessionOnConsoleKey|kCGSessionLoginDoneKey) : (.*)$/cu_\1=\2/p'; echo "cu_sessions=$(printf '%s\n' "$s" | /usr/bin/grep -c 'kCGSSessionUserNameKey :')"; echo "lw_root=$(/usr/bin/pgrep -x -u root loginwindow | /usr/bin/wc -l | /usr/bin/tr -d ' ')"; echo "lw_user=$(/usr/bin/pgrep -x -u "$c" loginwindow | /usr/bin/wc -l | /usr/bin/tr -d ' ')"; echo "finder=$(/usr/bin/pgrep -x -u "$c" Finder | /usr/bin/wc -l | /usr/bin/tr -d ' ')"; echo "who_console=$(/usr/bin/who | /usr/bin/awk '$2 == "console" { print $1; exit }')"
G
# R4 F5: the boot-scoped kernel disk log, guest boot epoch .. guest clock (L117 R5c/R5e predicate, unchanged)
read -r -d '' G_DISK <<'G'
s=$(/bin/date -r @EPOCH@ '+%Y-%m-%d %H:%M:%S') || exit 15
e=$(/bin/date -r @GNOW@ '+%Y-%m-%d %H:%M:%S') || exit 15
/usr/bin/log show --style compact --start "$s" --end "$e" --predicate '(process == "kernel" AND (sender == "apfs" OR sender == "IOStorageFamily" OR sender BEGINSWITH "AppleVirtIO" OR eventMessage CONTAINS[c] "apfs") AND (messageType == error OR messageType == fault OR eventMessage CONTAINS[c] "err" OR eventMessage CONTAINS[c] "fail" OR eventMessage CONTAINS[c] "corrupt" OR eventMessage CONTAINS[c] "unclean" OR eventMessage CONTAINS[c] "inconsisten")) OR process BEGINSWITH "fsck"'
G
# R11 (consultation H5): the positive control is one named, per-boot kernel producer: IOSurfaceRoot's
# "IOSurfaceRoot using IOSurfaceRootParavirtMapperInterface %p" (25G83 kernelcache/BootKC; seen once per boot on VM 104's
# serial console, evidence-20261210/vm104-serial.log:251).  No VM 102 `log show` record of it exists: A1 (P0, the
# window's first boot) confirms it before any measurement, else STOP.  The body also keeps every kernel paravirt /
# IOSurfaceRoot line of the boot (recorded) so that a failed P0 names the real producers.
PRED_LINE='IOSurfaceRoot using IOSurfaceRootParavirtMapperInterface'
read -r -d '' G_PRED <<'G'
s=$(/bin/date -r @EPOCH@ '+%Y-%m-%d %H:%M:%S') || exit 15
/usr/bin/log show --style compact --start "$s" --predicate 'process == "kernel" AND (eventMessage CONTAINS[c] "paravirt" OR eventMessage CONTAINS "IOSurfaceRoot")'
G
# R6 F4: the boot-wide query also reads the boot it ran in (boot epoch and session UUID, the gx id sources)
# R11 C4: `log show` records its own invocation (process log, subsystem com.apple.log, "log run noninteractively ...
#   args: ... '--predicate' '<this predicate>'"), and an unrestricted CONTAINS predicate matches that record by its own
#   text (R10 window, arm A1, 23:18:45Z: entries=1 matches=1, the only entry the tool's record).  The predicate excludes
#   exactly that record; every other emitter (the IOSurfaceParavirtMapperDevice kext's lines among them) stays counted.
#   Independently of how macOS evaluates it, the monitor's C4 count drops exactly that record of this query
#   (`logcount --self-pred "$C4_PRED"`: its real shape with '--predicate' '<C4_PRED>' in its args).  C4_PRED is the one
#   source of both.
C4_PRED='eventMessage CONTAINS "Host command timeout" AND NOT (process == "log" AND subsystem == "com.apple.log")'
read -r -d '' G_TFINAL <<'G'
g=$(/bin/date +%s) || exit 16
b=$(/usr/sbin/sysctl -n kern.boottime | /usr/bin/sed -n 's/^{ sec = \([0-9]*\),.*/\1/p') || exit 13
u=$(/usr/sbin/sysctl -n kern.bootsessionuuid) || exit 12
s=$(/bin/date -r @EPOCH@ '+%Y-%m-%d %H:%M:%S') || exit 15
printf 'GNOW=%s BOOT=%s BOOTUUID=%s\n' "$g" "$b" "$u"
/usr/bin/log show --style compact --start "$s" --predicate '@C4PRED@'
G
G_TFINAL=${G_TFINAL//@C4PRED@/"$C4_PRED"}
# R11 (consultation H7): the interval is bounded at the guest clock of the same call (as G_DISK), so the read is finite
read -r -d '' G_ERRLOG <<'G'
s=$(/bin/date -r @EPOCH@ '+%Y-%m-%d %H:%M:%S') || exit 15
e=$(/bin/date '+%Y-%m-%d %H:%M:%S') || exit 15
/usr/bin/log show --style compact --start "$s" --end "$e" --predicate 'messageType == error OR messageType == fault'
G
read -r -d '' G_WSREP <<'G'
s=$(/bin/date -r @EPOCH@ '+%Y-%m-%d %H:%M:%S') || exit 15
for d in /Library/Logs/DiagnosticReports "$HOME/Library/Logs/DiagnosticReports"; do
  if [ -d "$d" ]; then printf 'DIR %s present\n' "$d"; /usr/bin/find "$d" -maxdepth 1 -type f -iname '*WindowServer*' -newermt "$s"; printf 'FINDRC %s %s\n' "$d" "$?"; else printf 'DIR %s absent\n' "$d"; fi
done
G
# R5 F1: the guest Finder producer has its own bounded terminal: perl's alarm (@CAP@ s) survives its exec of osascript,
# so the burst ends in the guest by itself even when the host side (ssh) was cancelled; triage records that bound
read -r -d '' G_BURST <<'G'
/usr/bin/perl -e 'alarm shift; exec @ARGV or exit 127' @CAP@ /usr/bin/osascript -e 'set t0 to current date' -e 'set n to 0' -e 'tell application "Finder"' -e 'repeat while ((current date) - t0) < @SECS@' -e 'set w to make new Finder window to (path to applications folder)' -e 'set current view of w to icon view' -e 'delay 0.3' -e 'close w' -e 'set n to n + 1' -e 'end repeat' -e 'end tell' -e 'return "BURST_DONE n=" & n'
G
G_SLEEP='/usr/bin/pmset displaysleepnow'
G_WAKE='/usr/bin/caffeinate -u -t 5'
G_UWAKE='/usr/bin/caffeinate -u -t 2'      # R11 (H3): the recorded user-activity wake before each Burst and pre-Sleep capture
# R8 (b): the owner-setting read, read-only as GUSER, no credential: L117 R5n's SETREAD + LOCKREAD
# (/srv/project/_l117_products/icons-ab/l117-icons-arm.sh 59591a90, lines 111/114), the same commands and output lines
# with absolute paths: pmset -g (raw, "P| " prefixed), the per-host screen-saver idleTime, the root registry entry's
# IOConsoleUsers line.  R9 F2 (rulings 202703Z finding 2, 200435Z finding 1 for L117): the complete registry values:
# ioreg -w0 (no clipping by the tool), every "IOConsoleUsers" and every "IOConsoleLocked" line with no head and no cut
# (the monitor requires exactly one of each), `true` last so that an absent line reaches the parser (unknown: STOP).
# R9 observation (coordinator 2026-12-11, L117 R5n lockdiag A1 20261211T213345Z: the guest booted LOCKED because
# /Library/Preferences/com.apple.loginwindow autoLoginUserScreenLocked=1 makes loginwindow lock at autologin): the
# same read records that key (recorded only, not a gate: the lock witness decides)
G_DSET='p=$(/usr/bin/pmset -g 2>&1); echo "pmset rc=$?"; printf "%s\n" "$p" | /usr/bin/sed "s/^/P| /" | /usr/bin/head -n 60; i=$(/usr/bin/defaults -currentHost read com.apple.screensaver idleTime 2>&1); r=$?; echo "idle rc=$r idleTime=[$(printf "%s" "$i" | /usr/bin/tr "\n" " " | /usr/bin/cut -c1-200)]"; a=$(/usr/bin/defaults read /Library/Preferences/com.apple.loginwindow autoLoginUserScreenLocked 2>&1); r=$?; echo "autolock rc=$r value=[$(printf "%s" "$a" | /usr/bin/tr "\n" " " | /usr/bin/cut -c1-200)]"; o=$(/usr/sbin/ioreg -w0 -n Root -d1 2>&1); echo "ioreg rc=$?"; printf "%s\n" "$o" | /usr/bin/grep -o "\"IOConsoleUsers\" = .*"; printf "%s\n" "$o" | /usr/bin/grep -o "\"IOConsoleLocked\" = .*"; true'
# R9 F2 (ruling 202703Z finding 2; coordinator: port L117's fixed witness byte-identically so that both lanes agree):
# the next 73 lines (from "# R5n (ruling 200435Z" to lockstate's closing line) are a byte-identical copy of
# /srv/project/_l117_products/icons-ab/l117-icons-arm.sh sha256 1c747968be0d1392da82d1b68148284c66d57de6160a7bd79e91d462d06ce9fc
# lines 157-229 (lockparse: awk recursive descent, crossed delimiters parse=bad, the user compared in awk on the exact
# quoted value; lockstate: the fail-closed decision).  GUSER is this file's (dima); the stand's awk is mawk 1.3.4.
# R5n (ruling 200435Z finding 1; rework 2, ruling 203149Z finding 1): the IOConsoleUsers value parsed per session
# dictionary, fail-closed.  A strict tokenizer (quoted strings without escapes, barewords, <hex> data, ( ) { } , =) and a
# recursive-descent check of the WHOLE value: an array of dictionaries, each "key"=value, ...; every nested value is
# parsed by the same grammar (val: an array closes only with ")", a dictionary only with "}", so crossed delimiters such
# as ({"a"=1)} are parse=bad); anything else, a duplicate session key or trailing text is parse=bad.  The ONE session
# whose kCGSSessionOnConsoleKey is Yes gives the lock key and the user, and the user is compared to GUSER here, on the
# exact quoted value ("dima " is not dima): user_match=yes|no is the decision field; user= is display only, every byte
# outside [A-Za-z0-9._-] shown as "?".  Out: "parse=ok|bad:<why> sessions=N console_sessions=N user_match=yes|no
# lock_key=Yes|No|absent|other|? user=<display>", all fields free of spaces.
lockparse(){ awk -v pre='"IOConsoleUsers" = ' -v guser="$GUSER" '
  function bad(w) { printf "parse=bad:%s sessions=? console_sessions=? user_match=no lock_key=? user=?\n", w; done = 1; exit }
  function val() {
    if (T[p] == "(") { p++; if (T[p] == ")") { p++; return }
      while (1) { val(); if (T[p] == ",") { p++; continue }; if (T[p] == ")") { p++; return }; bad("array") } }
    if (T[p] == "{") { p++; if (T[p] == "}") { p++; return }
      while (1) { if (substr(T[p], 1, 1) != "S") bad("key"); p++; if (T[p] != "=") bad("equals"); p++; val()
        if (T[p] == ",") { p++; continue }; if (T[p] == "}") { p++; return }; bad("dict") } }
    if (T[p] ~ /^[SWD]/) { p++; return }
    bad("value") }
  { if (NR > 1) bad("lines"); line = $0 }
  END { if (done) exit; if (NR != 1) bad("lines")
    if (substr(line, 1, length(pre)) != pre) bad("prefix")
    s = substr(line, length(pre) + 1); n = length(s); nt = 0; i = 1
    while (i <= n) { c = substr(s, i, 1)
      if (c == " ") { i++; continue }
      if (index("(){},=", c)) { T[++nt] = c; i++; continue }
      if (c == "\"") { j = index(substr(s, i + 1), "\""); if (j == 0) bad("string"); v = substr(s, i + 1, j - 1)
        if (index(v, "\\")) bad("escape"); T[++nt] = "S" v; i += j + 1; continue }
      if (c == "<") { j = index(substr(s, i), ">"); if (j == 0) bad("data"); v = substr(s, i + 1, j - 2)
        if (v !~ /^[0-9A-Fa-f]*$/) bad("data"); T[++nt] = "D" v; i += j; continue }
      if (c ~ /[A-Za-z0-9_.+-]/) { j = i; while (j <= n && substr(s, j, 1) ~ /[A-Za-z0-9_.+-]/) j++
        T[++nt] = "W" substr(s, i, j - i); i = j; continue }
      bad("char") }
    p = 1; ns = 0; if (T[p] != "(") bad("array"); p++
    if (T[p] == ")") p++; else while (1) {
      if (T[p] != "{") bad("session"); ns++; p++
      if (T[p] == "}") p++; else while (1) {
        k = T[p]; if (substr(k, 1, 1) != "S") bad("key"); k = substr(k, 2); p++
        if (T[p] != "=") bad("equals"); p++
        if (T[p] == "(" || T[p] == "{") { val(); v = "N" } else if (T[p] ~ /^[SWD]/) { v = T[p]; p++ } else bad("value")
        if ((ns SUBSEP k) in KV) bad("duplicate"); KV[ns SUBSEP k] = v
        if (T[p] == ",") { p++; continue }; if (T[p] == "}") { p++; break }; bad("dict") }
      if (T[p] == ",") { p++; continue }; if (T[p] == ")") { p++; break }; bad("list") }
    if (p != nt + 1) bad("trailing")
    nc = 0; for (x = 1; x <= ns; x++) if ((x SUBSEP "kCGSSessionOnConsoleKey") in KV && KV[x SUBSEP "kCGSSessionOnConsoleKey"] == "WYes") { nc++; cx = x }
    um = "no"; ud = "?"; lk = "?"
    if (nc == 1) { if ((cx SUBSEP "kCGSSessionUserNameKey") in KV && substr(KV[cx SUBSEP "kCGSSessionUserNameKey"], 1, 1) == "S") {
        v = substr(KV[cx SUBSEP "kCGSSessionUserNameKey"], 2); if (guser != "" && v == guser) um = "yes"
        ud = v; gsub(/[^A-Za-z0-9._-]/, "?", ud); if (ud == "") ud = "?" }
      if (!((cx SUBSEP "CGSSessionScreenIsLocked") in KV)) lk = "absent"
      else { v = KV[cx SUBSEP "CGSSessionScreenIsLocked"]; lk = (v == "WYes") ? "Yes" : (v == "WNo") ? "No" : "other" } }
    printf "parse=ok sessions=%d console_sessions=%d user_match=%s lock_key=%s user=%s\n", ns, nc, um, lk, ud }'; }
# R5n: BODY -> "console_user=U on_console=Yes|? screen_locked=yes|no|unknown ioreg_rc=N sessions=N console_sessions=N
# user_match=yes|no lock_key=K console_locked=Yes|No|? parse=P".  Fail-closed (ruling 200435Z finding 1; rework 2,
# ruling 203149Z finding 1): unknown unless ioreg rc 0, exactly one IOConsoleUsers line that parses completely, exactly
# one on-console session whose user is exactly GUSER (user_match=yes, decided in the parser), and exactly one
# IOConsoleLocked line reading Yes or No; this whole predicate gates every definitive answer.  Then yes if that
# session's CGSSessionScreenIsLocked is Yes or the kernel's IOConsoleLocked is Yes; no only if the session's key is No
# or absent AND IOConsoleLocked is No; anything else unknown.  U is the parser's display form (no spaces).
# Source for "absent = not locked": xnu-12377.121.6 IOService::updateConsoleUsers (iokit/Kernel/IOService.cpp:7511-7576,
# /srv/project/reference/xnu-oss) counts a session locked only when the key is kOSBooleanTrue, derives the console lock
# from the logged-in state and CGSSessionScreenLockedTime, and publishes it as the root's IOConsoleLocked; all of these
# key strings are in the Tahoe 25G83 arm64e BootKernelExtensions.kc (pvg-reference-truth/20261128-arm64e-25G83).
lockstate(){ local b=$1 rc nu ncl pr ps ns nc um l u cl oc s=unknown
  rc=$(sed -n 's/^ioreg rc=\([0-9]*\)$/\1/p' "$b" 2>/dev/null | head -n 1)
  nu=$(grep -c '^"IOConsoleUsers" = ' "$b" 2>/dev/null); ncl=$(grep -c '^"IOConsoleLocked" = ' "$b" 2>/dev/null)
  if [ "$nu" = 1 ]; then pr=$(grep '^"IOConsoleUsers" = ' "$b" | lockparse); else pr="parse=bad:users-lines-${nu:-0} sessions=? console_sessions=? user_match=no lock_key=? user=?"; fi
  read -r ps ns nc um l u <<<"$pr"; ps=${ps#parse=}; ns=${ns#sessions=}; nc=${nc#console_sessions=}; um=${um#user_match=}; l=${l#lock_key=}; u=${u#user=}
  cl=""; [ "$ncl" = 1 ] && cl=$(sed -n 's/^"IOConsoleLocked" = \(Yes\|No\)$/\1/p' "$b"); cl=${cl:-?}; oc=?
  if [ "$rc" = 0 ] && [ "$ps" = ok ] && [ "$nc" = 1 ] && [ "$um" = yes ] && { [ "$cl" = Yes ] || [ "$cl" = No ]; }; then oc=Yes
    if [ "$l" = Yes ] || [ "$cl" = Yes ]; then s=yes; elif { [ "$l" = No ] || [ "$l" = absent ]; } && [ "$cl" = No ]; then s=no; fi; fi
  printf 'console_user=%s on_console=%s screen_locked=%s ioreg_rc=%s sessions=%s console_sessions=%s user_match=%s lock_key=%s console_locked=%s parse=%s' \
    "${u:-?}" "$oc" "$s" "${rc:-?}" "${ns:-?}" "${nc:-?}" "${um:-no}" "${l:-?}" "$cl" "${ps:-?}"; }
G_RT='/usr/sbin/sysctl -n kern.bootsessionuuid'   # R11 (H9): the round trip also reads the running boot's identity

# ---- helpers ----------------------------------------------------------------------------------------------------------------
ts(){ date -u +%FT%TZ; }
pv(){ [ "$DRY" = 1 ] && [ ! -r "$K/params" ] && { echo "<$1>"; return 0; }   # dry print: the S0-bound name
  awk -F= -v k="$1" '$1==k{print substr($0,length(k)+2); f=1} END{exit !f}' "$K/params" 2>/dev/null; }
slog(){ [ "$DRY" = 1 ] || printf '%s SEQ %s%s: %s\n' "$(ts)" "$PH" "${ARG:+ $ARG}" "$*" >> "$SEQLOG"; }
sha(){ local s; s=$(sha256sum < "$1" 2>/dev/null) || return 1; printf '%s' "${s:0:64}"; }
latch(){ [ -e "$ISTOP" ] && { printf '%s seq %s: %s\n' "$(ts)" "$PH" "$1" >> "$ISTOP"; return 0; }
  printf '%s seq %s%s: %s\n' "$(ts)" "$PH" "${ARG:+ $ARG}" "$1" > "$ISTOP.tmp.$$" && sync "$ISTOP.tmp.$$" && mv "$ISTOP.tmp.$$" "$ISTOP" \
    && sync "$K" || echo "LATCH WRITE FAILED" >&2; }
cok(){ [ "$(sha "$CTLP")" = "$CTL_SHA" ] && [ "$(sha "$INVP")" = "$INV_SHA" ] && [ "$(sha "$MON")" = "$MON_SHA" ]; }
pidstart(){ local s; s=$(sed 's/.*) //' "/proc/$1/stat" 2>/dev/null) || return 1; awk '{print $20}' <<<"$s"; }
pstate(){ local s; s=$(sed 's/.*) //' "/proc/$1/stat" 2>/dev/null) || return 1; awk '{print $1}' <<<"$s"; }
alive(){ [ -d "/proc/$1" ] && [ "$(pstate "$1")" != Z ]; }
left(){ local d; d=$(cat "$DL" 2>/dev/null) && [[ $d =~ ^[0-9]+$ ]] || { echo -1; return 0; }; echo $(( d - $(date +%s) )); }
# R4 F3: work steps keep the triage and the exit reserves; triage keeps the exit reserve; an exit step keeps the caps of
# the exit steps after it (XREM)
avail(){ case $BUDGET in reserve) echo $(( $(left) - EXIT_RESERVE_S - TRIAGE_RESERVE_S ));; window) echo $(( $(left) - XREM ));; *) echo 999999;; esac; }
tavail(){ case $BUDGET in reserve) echo $(( $(left) - EXIT_RESERVE_S ));; window) left;; *) echo 999999;; esac; }   # exit: no later step runs after a STOP
xat(){ local e on=0; XCUR=$1; XREM=0; for e in $XPLAN; do [ $on = 1 ] && XREM=$(( XREM + ${e#*:} )); [ "${e%%:*}" = "$1" ] && on=1; done
  [ $on = 1 ] || { echo "xat: [$1] is not an exit-plan step" >&2; exit 2; }; }
xremaining(){ # WHY: the exit stopped or refused; the claim is kept; what remains, the latches and the read-only facts
  local f e on=0; [ "$DRY" = 1 ] && return 0; f=$PD/exit-remaining-$(date -u +%Y%m%dT%H%M%SZ)-$$.txt
  { echo "# L126 exit stopped or refused at $(ts): $1"
    echo "exit step: ${XCUR:-entry}; the claim: $(claimstate)"
    echo "remaining exit steps (cap s), from the current one:"
    for e in $XPLAN; do [ "${e%%:*}" = "${XCUR:-own}" ] && on=1; [ $on = 1 ] && echo "  ${e%%:*} ${e#*:}"; done
    echo "latches: L126.STOP [$(head -1 "$ISTOP" 2>/dev/null)] PANEL.STOP [$(head -1 "$PSTOP" 2>/dev/null)]"
    # R5 F2: the read-only facts and mf-show only inside the remaining deadline (each bounded; skipped, and said so,
    # when the deadline leaves less)
    if [ "$(tavail)" -gt 70 ]; then facts; else echo "facts: skipped ($(tavail) s to the deadline)"; fi
    if cok && [ -s "$K/current-run" ] && [ "$(tavail)" -gt 30 ]; then echo "--- mf-show (read-only)"; ctlx 20 mf-show
    else echo "mf-show: not run"; fi; } > "$f" 2>&1
  slog "exit remaining recorded: $f"; }
# R4 F1: session custody.  Every step is a session leader (setsid); GNU timeout moves itself and its command into a
# new process GROUP but stays in the session, so the session id finds every descendant that did not daemonize.
sessmembers(){ cat /proc/[0-9]*/stat 2>/dev/null | awk -v s="$SID_Q" '{ n = 0; for (i = length($0); i > 0; i--) if (substr($0, i, 1) == ")") { n = i; break }
    split(substr($0, n + 2), f, " "); if (f[4] == s && f[1] != "Z") print $1 }'; }
# R5 F2: bounded at KG s in all (TERM, <= 3 s, KILL, <= 2 s); the leader is waited for only once it is no longer
# alive (no second unbounded wait); a survivor is an explicit failure recorded under $K (recovery custody: the claim
# is not released while a recorded survivor lives)
KG=6
killsess(){ local SID_Q=$1 p n i; for p in $(sessmembers); do kill -TERM "$p" 2>/dev/null; done
  for i in $(seq 12); do n=$(sessmembers | wc -l); [ "$n" = 0 ] && break; sleep 0.25; done
  [ "$n" = 0 ] || for p in $(sessmembers); do kill -KILL "$p" 2>/dev/null; done
  for i in $(seq 8); do n=$(sessmembers | wc -l); [ "$n" = 0 ] && break; sleep 0.25; done
  alive "$1" || wait "$1" 2>/dev/null
  [ "$n" = 0 ] || { survivor "session $1" "$(sessmembers | paste -sd' ')"; return 1; }; }
survivor(){ local f=$K/survivors-$(date -u +%Y%m%dT%H%M%SZ)-$$-$RANDOM.txt p
  { echo "# $(ts) $1: member(s) survived TERM and KILL (the claim stays held while any of them lives)"
    for p in $2; do printf '%s %s\n' "$p" "$(tr '\0' ' ' < "/proc/$p/cmdline" 2>/dev/null | cut -c1-200)"; done; } > "$f"
  slog "SURVIVOR $1: [$2] recorded in $f"; }
survalive(){ local f p; for f in "$K"/survivors-*.txt; do [ -f "$f" ] || continue
    for p in $(grep -v '^#' "$f" | cut -d' ' -f1); do alive "$p" && return 0; done; done; return 1; }
claimok(){ local c; c=$(cat "$K/lock.claim" 2>/dev/null) && [ -n "$c" ] && [ "$(cat "$LANED/lock.state" 2>/dev/null)" = held ] \
    && [ "$(cat "$LANED/lock.owner" 2>/dev/null)" = "L126 $c" ]; }
# one coherent unit observation (the controller's ushow): each of the five keys exactly once, well formed; sets UA UP UJ UI
ushow(){ local o k v seen=" "; UA="" UP="" UJ="" UI="" USUB=""
  o=$(timeout 10 systemctl show -p ActiveState,SubState,MainPID,Job,InvocationID "$1") || return 1
  while IFS='=' read -r k v; do case "$seen" in *" $k "*) return 1;; esac; seen+="$k "
    case $k in ActiveState) UA=$v;; SubState) USUB=$v;; MainPID) UP=$v;; Job) UJ=$v;; InvocationID) UI=$v;; *) return 1;; esac
  done <<<"$o"
  [ "$(wc -w <<<"$seen")" = 5 ] && [[ $UA =~ ^[a-z-]+$ ]] && [[ $UP =~ ^[0-9]+$ ]] && [[ $UJ =~ ^[0-9]*$ ]] && [[ $UI =~ ^[0-9a-f]*$ ]]; }
ctlx(){ local t=$1; shift   # SECS OP...: the bounded triage call (timeout runs the controller itself, not a shell function)
  timeout "$t" env -u L125_ROOT -u L125_PROC -u L125_INV -u L125_TEST_REC_S L125_K="$K" L125_LANE=L126 "$CTLP" "$@"; }
facts(){ echo "FACTS $(ts) (read-only; no bound object runs)"
  for f in "$ISTOP" "$PSTOP" "$LANED/lock.state" "$LANED/lock.owner" "$K/lock.claim" "$K/panelctl.pin" "$K/seat.held" "$DL"; do
    printf '%s: %s\n' "$f" "$(head -c 300 "$f" 2>/dev/null | tr '\n' ' ' || echo '<absent>')"; done
  for f in "$CTLP" "$INVP" "$MON" "$SELF"; do printf 'sha %s %s\n' "$(sha "$f" || echo '<unreadable>')" "$f"; done
  ls -l "$PD" "$DD" 2>&1; timeout 10 qm status 102 2>&1
  for u in $U102 qdev-host-device@104-gpu0r $U103 v-aux-seat intx-watch-102; do printf '%s %s\n' "$u" "$(timeout 10 systemctl is-active "$u" 2>&1)"; done; }

# ---- ownership (finding 1): only recorded invocations are ever stopped ---------------------------------------------------------
ownrec(){ # NAME UNIT: right after a successful launch, record its invocation under the arm
  [ "$DRY" = 1 ] && { echo "OWNREC $1: record $2's InvocationID and MainPID in $A/own-$1 (active required)"; return 0; }
  ushow "$2" || triage "ownership record: the $2 query failed after its launch (the unit ends by RuntimeMaxSec; not stopped)"
  [ "$UA" = active ] && [ -n "$UI" ] && [ "$UP" -gt 1 ] || triage "$2 is not an active invocation after its launch ($UA $UI $UP)"
  printf '%s %s %s\n' "$2" "$UI" "$UP" > "$A/own-$1.tmp" && mv "$A/own-$1.tmp" "$A/own-$1" || triage "own-$1 write failed"
  slog "owned: $1 = $2 invocation $UI pid $UP"; }
# R6 F1: the pinned watcher's SIGTERM handler exits at once, inside a snapshot too (intx-watch.py:568; it writes
# trigger.txt first, TRIGGERED last: :329/:441), and nothing in it disarms.  So it is never signalled to stop while it
# may fire: SIGSTOP first and every thread confirmed stopped (it cannot fire or write any more), then its fired state is
# read from what it wrote: no TRIGGER line in watch.log and no trigger.txt = DISARMED, stopped as it is (systemd sends
# SIGCONT right after SIGTERM, systemd.kill(5)); fired = SIGCONT and a drain of L126_WDRAIN s (charged by the caller)
# for TRIGGERED or its own exit; the partial snapshot is kept either way and the actual result is recorded
tstates(){ cat /proc/"$1"/task/[0-9]*/stat 2>/dev/null | sed 's/.*) //' | cut -d' ' -f1 | sort -u | paste -sd' '; }
# R7 F1: the watcher logs "TRIGGER <reason>" (flushed, intx-watch.py:85/:329) BEFORE it creates trigger.txt, and opens
# TRIGGERED ("w", :105) before it writes the terminal line (:439), then appends the marker and logs "snapshot done in"
wfired(){ [ -e "$1/trigger.txt" ] || [ -e "$1/TRIGGERED" ] || grep -q -E '^[^ ]+ TRIGGER ' "$1/watch.log" 2>/dev/null; }
# the COMPLETE terminal: TRIGGERED is exactly one newline-terminated "INTX-WATCH TRIGGERED vm=102 ... snapshot=/..." line
# AND watch.log holds the "snapshot done in" line written after it; anything less (an empty or partial TRIGGERED) is
# an incomplete terminal: a partial snapshot
wterm(){ [ "$(grep -c '' "$1/TRIGGERED" 2>/dev/null)" = 1 ] && [ -z "$(tail -c 1 "$1/TRIGGERED")" ] \
  && grep -q -x -E '[^ ]+ INTX-WATCH TRIGGERED vm=102 .* snapshot=/[^ ]+' "$1/TRIGGERED" \
  && grep -q -E '^[^ ]+ snapshot done in ' "$1/watch.log" 2>/dev/null; }
# the checked cleanup disposition: ONE line per cleanup in ARMDIR/watch-stop.txt, "<ts> watcher <pid>: DISPOSITION=<D>
# <detail>"; D = DISARMED (the only one that permits arm credit) | FIRED_TERMINAL | FIRED_PARTIAL | UNCONFIRMED | ENDED
wrec(){ printf '%s watcher %s: DISPOSITION=%s %s\n' "$(ts)" "$2" "$3" "$4" >> "$1/watch-stop.txt" || slog "wrec: $1/watch-stop.txt write failed"
  slog "watcher cleanup: DISPOSITION=$3 $4 ($1/watch-stop.txt)"; }
wdisp(){ local l re='^[^ ]+ watcher [0-9]+: DISPOSITION=(DISARMED|FIRED_TERMINAL|FIRED_PARTIAL|UNCONFIRMED|ENDED) '
  l=$(tail -n 1 "$1/watch-stop.txt" 2>/dev/null) && [[ $l =~ $re ]] && echo "${BASH_REMATCH[1]}" || echo NONE; }
wquiesce(){ # OWNFILE PID: the owned watcher of that arm, its current recorded invocation's MainPID
  local a d p=$2 n s="" c=${L126_WDRAIN:-0} t0 e r="" k
  a=$(dirname "$1"); d=$a/intx-watch; [[ $c =~ ^[0-9]+$ ]] || c=0; t0=$(date +%s)
  kill -STOP "$p" 2>/dev/null
  for n in $(seq 30); do s=$(tstates "$p"); case $s in ""|T) break;; esac; sleep 0.1; done
  if [ -z "$s" ]; then k=ENDED; r="before its stop (pid $p gone; files: $(ls "$d" 2>/dev/null | paste -sd' '))"
  elif [ "$s" = T ] && ! wfired "$d"; then k=DISARMED; r="every thread of pid $p stopped (SIGSTOP) with no TRIGGER line, no trigger.txt and no TRIGGERED; stopped as it is"
  else
    [ "$s" = T ] || r="the stop of pid $p is unconfirmed (thread states [$s]); "
    kill -CONT "$p" 2>/dev/null; e=$(( $(date +%s) + c ))
    while ! wterm "$d" && alive "$p" && [ "$(date +%s)" -lt "$e" ]; do sleep 0.25; done
    if wterm "$d"; then k=FIRED_TERMINAL; r="${r}resumed; the complete terminal (TRIGGERED line + snapshot done) after $(( $(date +%s) - t0 )) s (drain bound ${c} s)"
    elif wfired "$d"; then k=FIRED_PARTIAL
      if alive "$p"; then r="${r}resumed; drain bound ${c} s reached"; else r="${r}resumed; the watcher ended"; fi
      r="$r without the complete terminal (TRIGGERED $([ -e "$d/TRIGGERED" ] && echo "incomplete: $(stat -c %s "$d/TRIGGERED") bytes" || echo absent)): partial snapshot kept ($(ls "$d" | paste -sd' '))"
    else k=UNCONFIRMED; r="${r}no trigger seen; resumed and stopped: NOT confirmed disarmed"; fi
  fi
  wrec "$a" "$p" "$k" "$r"; }
# the arm gate after cleanup: credit only for a DISARMED disposition and no trigger artifact of any kind (log line,
# trigger.txt, TRIGGERED, marker); prints the reason otherwise
wgate(){ local a=$1 k; k=$(wdisp "$a")
  [ "$k" = DISARMED ] || { echo "watcher cleanup disposition $k: $(tail -n 1 "$a/watch-stop.txt" 2>/dev/null || echo 'no cleanup record')"; return 1; }
  ! wfired "$a/intx-watch" && [ ! -e "$a/INTX-WATCH.marker" ] || { echo "a trigger artifact after a DISARMED cleanup ($(ls "$a/intx-watch" | paste -sd' '))"; return 1; }; }
ownstop(){ # FILES...: stop each recorded invocation that is still the unit's current one; anything else is left alone
  local f u i p rc=0 k wo
  [ "$DRY" = 1 ] && { echo "OWNSTOP: for each own-* record (the watcher's first): stop the unit only if its current InvocationID is the recorded one; the watcher quiesced first (SIGSTOP; DISARMED, or fired: SIGCONT + a drain of L126_WDRAIN s for the complete terminal); its checked disposition (DISARMED|FIRED_TERMINAL|FIRED_PARTIAL|UNCONFIRMED|ENDED) recorded once in watch-stop.txt"; return 0; }
  set -- $(printf '%s\n' "$@" | grep '/own-watch$') $(printf '%s\n' "$@" | grep -v '/own-watch$')   # R6 F1: the watcher first
  for f in "$@"; do [ -f "$f" ] || continue
    # R7 F1: a watcher record that is not quiesced here gets its disposition recorded, once (the first cleanup's)
    wo=""; [ "${f##*/}" = own-watch ] && [ ! -e "$(dirname "$f")/watch-stop.txt" ] && wo=$(dirname "$f")
    read -r u i p < "$f" || { slog "ownstop: $f unreadable"; [ -z "$wo" ] || wrec "$wo" 0 UNCONFIRMED "the ownership record $f is unreadable"; rc=1; continue; }
    ushow "$u" || { slog "ownstop: $u query failed: left alone"; [ -z "$wo" ] || wrec "$wo" 0 UNCONFIRMED "the query of $u failed: left alone"; rc=1; continue; }
    [ "$UI" = "$i" ] || { slog "ownstop: $u is invocation [$UI], not the recorded $i: not ours, untouched"; [ -z "$wo" ] || wrec "$wo" 0 ENDED "$u is invocation [$UI], not the recorded $i (files: $(ls "$wo/intx-watch" 2>/dev/null | paste -sd' '))"; continue; }
    case $UA in inactive|failed) slog "ownstop: $u ($i) already $UA"; [ -z "$wo" ] || wrec "$wo" 0 ENDED "$u ($i) already $UA (files: $(ls "$wo/intx-watch" 2>/dev/null | paste -sd' '))"; continue;; esac
    [ "${f##*/}" = own-watch ] && ! [ "$UP" -gt 1 ] 2>/dev/null && [ -n "$wo" ] && wrec "$wo" 0 UNCONFIRMED "$u ($i) is $UA without a MainPID: stopped unquiesced"
    if [ "${f##*/}" = own-watch ] && [ "$UP" -gt 1 ]; then wquiesce "$f" "$UP"
      ushow "$u" || { slog "ownstop: $u query after the quiesce failed: left alone"; rc=1; continue; }
      # a watcher that finished its snapshot exits by itself; its transient unit is then unloaded (no invocation)
      [ -z "$UI" ] && [ "$UA" = inactive ] && { slog "ownstop: $u ($i) ended by itself (unit unloaded)"; continue; }
      [ "$UI" = "$i" ] || { slog "ownstop: $u is invocation [$UI] after the quiesce, not $i: left alone"; rc=1; continue; }
      case $UA in inactive|failed) slog "ownstop: $u ($i) ended by itself ($UA)"; continue;; esac; fi
    timeout 30 systemctl stop "$u" >> "$SEQLOG" 2>&1; k=$?
    for _ in $(seq 20); do ushow "$u" && { [ "$UI" != "$i" ] || [ "$UA" = inactive ] || [ "$UA" = failed ]; } && break; sleep 1; done
    if ushow "$u" && { [ "$UI" != "$i" ] || [ "$UA" = inactive ] || [ "$UA" = failed ]; }; then slog "ownstop: $u ($i) stopped (rc $k)"
    else slog "ownstop: $u ($i) still $UA after stop rc $k"; rc=1; fi
  done; return $rc; }

# ---- the arm monitor (finding 2): this sequence's child, from readiness through collection ------------------------------------
malive(){ [ -n "$MPID" ] && alive "$MPID" && [ "$(pidstart "$MPID")" = "$MSTART" ]; }
monchk(){ [ -n "$MONF" ] || return 0
  [ -s "$MONF" ] && triage "monitor STOP ($1): $(head -1 "$MONF")"
  malive || triage "the arm monitor (pid $MPID) ended by itself ($1)"; }
monkill(){ [ -n "$MPID" ] || return 0; local i c   # triage: the latch is written first; the monitor stops at its next poll
  # R5 F2: the wait is charged to the triage budget (what the must-run items after it leave, KG for the reap)
  c=$(tcap "$TC_MON" $(( TC_OWN + TC_PUB + KG )))
  for i in $(seq $(( c * 2 ))); do malive || break; sleep 0.5; done
  malive && { slog "monitor $MPID did not end on the latch within ${c} s: its session is reaped"; }
  monreap; }
# R5 F1: the monitor is a session leader (setsid); its journal follower stays in that session.  Whether the monitor
# ended, was killed (SIGKILL included) or is still running, its whole session is reaped by session id and must be
# empty before the sequence proceeds; a survivor is recorded (survivor) and fails the step
monreap(){ [ -n "$MPID" ] || return 0; local s=$MPID; MPID=""; MONF=""
  if killsess "$s"; then slog "monitor session $s: no member left"; return 0; fi
  return 1; }
budgetchk(){ [ "$BUDGET" = none ] && return 0; [ "$(avail)" -gt 5 ] || triage "the window budget is spent ($BUDGET: $(left) s to the deadline, exit reserve ${EXIT_RESERVE_S} s)"; }

# ---- triage: latch first; then only this lane's own objects; read-only otherwise ------------------------------------------------
# R4 F1/F3: every triage item is bounded and inside ONE deadline: tavail = deadline - exit reserve (exit phase: the caps
# of the exit steps still to come).  Must-run items (the monitor, ownership cleanup, the handoff publication) keep
# their own caps (they are inside TRIAGE_RESERVE_S); evidence items (a fired watcher's snapshot window, the journal,
# the read-only controller facts) get what is left after the must-run items still to come, and yield first (skipped,
# recorded) when nothing is left.
tcap(){ local c=$1 l; l=$(( $(tavail) - $2 )); [ "$l" -lt "$c" ] && c=$l; [ "$c" -gt 0 ] && echo "$c" || echo 0; }
snaprec(){ # R6 F2: the watcher's snapshot inventory (an optional evidence item after ownership cleanup and the pending
  # record: it yields at the budget edge); its drain ran inside ownership cleanup (wquiesce).  R7 F1: it runs for any
  # trigger artifact (a logged TRIGGER line included) or any cleanup disposition other than DISARMED, and reports the
  # terminal as COMPLETE only by wterm (an empty or partial TRIGGERED is INCOMPLETE) with the checked disposition
  local d=$A/intx-watch c k
  [ -n "$A" ] || return 0; k=$(wdisp "$A")
  { wfired "$d" || { [ "$k" != DISARMED ] && [ "$k" != NONE ]; }; } || return 0
  c=$(tcap 10 0); [ "$c" -gt $(( KG + 2 )) ] || { slog "triage: snapshot inventory skipped (no triage budget left; $A/watch-stop.txt holds the cleanup disposition $k)"; return 0; }
  RAVAIL=tavail runstep "$c" m "$SELF wsnap $A > $A/triage-snapshot.txt 2>&1"
  slog "snapshot state recorded (rc $RRC; $A/triage-snapshot.txt; disposition $k; terminal $(wterm "$d" && echo COMPLETE || echo INCOMPLETE))"; }
wsnap(){ # ARMDIR: the inventory itself (stdout): disposition, terminal, logged trigger lines, every file with size and sha
  local a=$1 d=$1/intx-watch i
  echo "# snapshot state at $(date -u +%FT%TZ)"
  echo "cleanup: $(tail -n 1 "$a/watch-stop.txt" 2>/dev/null || echo 'no cleanup record')"
  echo "disposition: $(wdisp "$a")"
  if wterm "$d"; then echo "terminal: COMPLETE (TRIGGERED line + snapshot done)"
  else echo "terminal: INCOMPLETE (TRIGGERED $([ -e "$d/TRIGGERED" ] && echo "$(stat -c %s "$d/TRIGGERED") bytes" || echo absent)): partial snapshot kept"; fi
  i=$(grep -c -E '^[^ ]+ TRIGGER ' "$d/watch.log" 2>/dev/null); echo "logged trigger lines: ${i:-0}"; grep -E '^[^ ]+ TRIGGER ' "$d/watch.log" 2>/dev/null | head -n 5 | cut -c1-300
  for i in "$d"/*; do [ -f "$i" ] && printf '%s %s %s\n' "$(stat -c %s "$i")" "$(sha256sum < "$i" | cut -c1-64)" "${i##*/}"; done; return 0; }
# R5 F2: the observed claim state, for every STOP and refusal record (a release that took effect is never "kept")
claimstate(){ if claimok; then echo "KEPT (live L126 claim)"
  elif [ "$(cat "$LANED/lock.state" 2>/dev/null)" = released ]; then echo "RELEASED (lock.state released; only the post-release records remain: 'exit')"
  else echo "NOT LIVE (lock.state [$(cat "$LANED/lock.state" 2>/dev/null)], owner [$(cat "$LANED/lock.owner" 2>/dev/null)])"; fi; }
# R5 F2: the pending-boot publication as a bounded step (its cap is TC_PUB / XC_PUB); the join context passes by env
pubstep(){ local q; q="L126_LJ=$(printf %q "$LASTJOIN") L126_IF=$(printf %q "$INFLIGHT") $SELF pub $(printf %q "$1") ${2:-}"
  RAVAIL=${3:-tavail} runstep "${4:-$TC_PUB}" m "$q"; [ "$RRC" = 0 ]; }
recstep(){ RAVAIL=avail runstep "$XC_PUB" m "L126_LJ=$(printf %q "$LASTJOIN") L126_XPUB=$(printf %q "$XPUB") $SELF rec"; [ "$RRC" = 0 ]; }
triage(){ local why=$1 o r c
  [ "$DRY" = 1 ] && { echo "TRIAGE: $why"; exit 4; }
  [ -n "${IN_TRIAGE:-}" ] && { slog "nested STOP inside triage: $why"; exit 4; }
  IN_TRIAGE=1; latch "$why"; slog "STOP ($why): latched $ISTOP; triage budget $(tavail) s"
  monkill                                                                      # must (TC_MON)
  # each triage item runs in its own session under the triage budget (RAVAIL=tavail): a cut item is reaped with every
  # producer it started (the controller's own `timeout`-grouped children included) before the next item.  R6 F1/F2:
  # ownership cleanup quiesces the watcher first (a fired one drains up to c s, leaving the publication's cap), then
  # the pending record; the snapshot inventory is optional evidence after both
  if [ -n "$(ls "$AD"/*/own-* 2>/dev/null)" ]; then                           # must (TC_OWN + the drain)
    c=$(tcap $TC_SNAP $(( TC_OWN + TC_PUB )))
    RAVAIL=tavail runstep "$(( TC_OWN + c ))" m "L126_WDRAIN=$c $SELF own $AD/*/own-* >> $SEQLOG 2>&1"; slog "triage own rc=$RRC"; fi
  pubstep "STOP in phase $PH${ARG:+ $ARG}: $why" || slog "PENDING-BOOT-CHECK PUBLICATION FAILED rc $RRC (see the join records in $PD)"   # must (TC_PUB)
  snaprec                                                                      # evidence
  c=$(tcap $TC_JC 0)                                                           # evidence
  if [ -n "$A" ] && [ -f "$A/arm.pin" ]; then if [ "$c" -gt 2 ]; then RAVAIL=tavail runstep "$c" m "$SELF jc $A stop >> $SEQLOG 2>&1"; slog "triage jc rc=$RRC"
    else slog "triage: journal collection skipped (no triage budget left)"; fi; fi
  if cok; then
    for o in "stop-show $TC_SHOW" "inventory $TC_INV" "state $TC_STATE"; do set -- $o; c=$(tcap "$2" 0)
      [ "$1" = state ] && [ ! -e "$K/104.pin" ] && { slog "triage: 104 is not pinned yet; state 104 not run (it latches without a pin)"; continue; }
      [ "$c" -gt 2 ] || { slog "triage: ctl $1 skipped (no triage budget left)"; continue; }
      if [ "$1" = state ]; then RAVAIL=tavail runstep "$c" m "$C state 104 >> $SEQLOG 2>&1"; else RAVAIL=tavail runstep "$c" m "$C $1 >> $SEQLOG 2>&1"; fi
      slog "triage ctl $1 rc=$RRC"; done
  elif [ "$(tavail)" -gt 70 ]; then slog "a bound object does not hash to its pin: direct facts only"; facts >> "$SEQLOG" 2>&1
  else slog "a bound object does not hash to its pin; facts skipped (no triage budget left)"; fi
  [ "$PH" != exit ] || xremaining "STOP: $why"
  echo "STOP: $why (latched $ISTOP; claim $(claimstate); recorded invocations stopped; read-only triage in $SEQLOG; next: 'exit' if the controller is clear and 104 KNOWN, else the coordinator)"
  exit 4; }

# ---- steps: literal command, bounded, its own process group; rc decides ---------------------------------------------------------
# runstep CAP KIND CMD (R4 F1): the bounded run in its own session; never triages.  Sets RRC (the rc; 124 = cut, 125 =
# not started) and RWHY (empty, or why it was cut).  KIND c = cancellable (evidence, waits, guest actions): MON.STOP or
# the death of the bound monitor ends it at once; m = a controller mutation (its cap is a last resort).  A cut step's
# whole session is reaped (TERM, then KILL) before anything else runs.  CAP is cut to the budget (avail).
runstep(){ local cap=$1 kind=$2 l p t0 SID_Q; shift 2; local cmd="$*"; RRC=0; RWHY=""
  l=$(${RAVAIL:-avail}); [ "$l" -gt $(( KG + 2 )) ] || { RRC=125; RWHY="the window budget is spent before [$cmd] ($(left) s to the deadline; reserves: exit ${EXIT_RESERVE_S} s, triage ${TRIAGE_RESERVE_S} s, later exit steps ${XREM} s)"; slog "$RWHY"; return 0; }
  # R5 F2: CAP covers the whole step, its teardown included: the producer runs for CAP - KG s at most, so a cut step's
  # termination (killsess, <= KG s) ends inside its cap and inside the budget, and the later reserves stay intact
  [ "$cap" -le "$l" ] || cap=$l
  [ "$cap" -ge $(( KG + 2 )) ] || { RRC=125; RWHY="the cap ${cap}s of [$cmd] does not cover the ${KG}s teardown reserve"; slog "$RWHY"; return 0; }
  cap=$(( cap - KG ))
  slog "$cmd [cap ${cap}s $kind]"; t0=$(date +%s)
  setsid bash -o pipefail -c "$cmd" < /dev/null & p=$!; SID_Q=$p
  # the step ends when its whole session has ended: a separately grouped producer (a controller's `timeout`-bounded
  # child, a guest ssh) that outlives the step's leader is waited for under the same cap and cancellation rules
  while alive "$p" || [ -n "$(sessmembers)" ]; do
    if [ "$kind" = c ] && [ -n "$MONF" ]; then
      if [ -s "$MONF" ]; then RWHY="monitor STOP during [$cmd]: $(head -1 "$MONF")"; break; fi
      malive || { RWHY="the bound arm monitor (pid $MPID) ended during [$cmd] without a STOP record"; break; }
    fi
    [ $(( $(date +%s) - t0 )) -ge "$cap" ] && { RWHY="the step cap ${cap}s was reached: [$cmd]"; break; }
    sleep 0.25; done
  if [ -n "$RWHY" ]; then RRC=124; killsess "$p" || RWHY="$RWHY (a SURVIVOR of its session is recorded under $K; the claim stays held)"
  else wait "$p"; RRC=$?; fi
  slog "rc=$RRC ($(( $(date +%s) - t0 )) s)${RWHY:+ CUT: $RWHY}"; }
step(){ local cap=$1 kind=$2; shift 2; local cmd="$*"
  if [ "$DRY" = 1 ]; then printf '[cap %ss %s] %s\n' "$cap" "$kind" "$cmd"; return 0; fi
  cok || triage "a bound object changed (before: $cmd)"
  monchk "before: $cmd"
  runstep "$cap" "$kind" "$cmd"
  [ -z "$RWHY" ] || triage "$RWHY"
  [ "$RRC" = 0 ] || triage "[$cmd] -> rc $RRC"
  monchk "after: $cmd"; }
waitc(){ [ "$DRY" = 1 ] && { echo "WAIT $1 s (cancellable: monitor STOP, budget)"; return 0; }
  local e=$(( $(date +%s) + $1 )); while [ "$(date +%s)" -lt "$e" ]; do monchk "wait"; budgetchk; sleep 1; done; }
pmark(){ [ "$DRY" = 1 ] && { echo "PHASE-MARK $1 $2 + DISPLAY STATE: [cap 20s c] python3 -I $MON frame --pid <PID> --ctl $C102 --expect any --out $A/disp-$2-$1.json (R9 F1: a failed or cut read, or a monitor STOP during it, is a STOP before the next step)"; return 0; }
  printf '%s\t%s\t%s\n' "$1" "$2" "$(date +%s.%N)" >> "$A/phases.tsv" || triage "phases.tsv write"
  # R7 (W): the bound endpoint's display state at each phase edge, for C3's per-phase display comparison and (R8 (c))
  # the relative rule; the monitor's live journal follower records the transitions inside the phase in display.tsv.
  # R9 F1 (ruling 202703Z finding 1): a read that fails, is cut, or meets a monitor STOP is a STOP here: no workload
  # runs after a mark whose display state is unread (the monitor's absolute rule no longer waits for this read)
  runstep 20 c "python3 -I $MON frame --pid $PID --ctl $C102 --expect any --out $A/disp-$2-$1.json"
  slog "display state at $1 $2: $(sed -n 's/.*"state": "\([a-z]*\)".*/\1/p' "$A/disp-$2-$1.json" 2>/dev/null | head -n 1) (rc $RRC)"
  [ -z "$RWHY" ] || triage "$RWHY"
  [ "$RRC" = 0 ] || triage "the display read at the $1 mark of $2 failed: [frame --expect any --out $A/disp-$2-$1.json] -> rc $RRC"; }
phase(){ pmark begin "$1"; waitc "$2"; pmark end "$1"; }
# R8 (a): the epoch just before a sleep/wake call (the journal edge must follow it); dry: a name
tnow(){ [ "$DRY" = 1 ] && echo "<T_$1>" || date +%s.%N; }
entry(){ # work: no latch at all; exit: PANEL.STOP refuses, an L126.STOP is recorded and the cleanup runs
  [ "$DRY" = 1 ] && { echo "ENTRY $PH ($1): refuse if $PSTOP exists or an arm's MON.STOP names a live viewer$([ "$1" = work ] && echo " or $ISTOP exists")"; return 0; }
  [ ! -e "$PSTOP" ] || { [ "$1" = exit ] && [ -d "$PD" ] && xremaining "refused: the controller latch $PSTOP exists"
    echo "REFUSE $PH: $PSTOP exists ($(head -1 "$PSTOP")): the claim and evidence stay for coordinator recovery"; exit 3; }
  # R11 REWORK F1 (belt and braces): a monitor's live-viewer STOP is a panel positive even if its PANEL.STOP write failed
  local v; v=$(grep -l -s -F 'a Display1 viewer is attached' "$AD"/*/MON.STOP 2>/dev/null | head -n 1)
  [ -z "$v" ] || { [ "$1" = exit ] && [ -d "$PD" ] && xremaining "refused: a live-viewer STOP ($v) takes the panel STOP path"
    echo "REFUSE $PH: a live-viewer STOP in $v ($(head -1 "$v")): the panel STOP path; the claim and evidence stay for coordinator recovery"; exit 3; }
  [ "$1" = exit ] || [ ! -e "$ISTOP" ] || { echo "REFUSE $PH: $ISTOP exists ($(head -1 "$ISTOP")): only 'exit' runs after a STOP"; exit 3; }
  mkdir -p "$PD" "$AD" || { echo "REFUSE $PH: mkdir"; exit 3; }; slog "entry ($1)"; }
mark(){ step 10 c "(set -C; echo \"$2 \$(date -u +%FT%TZ)\" > $PD/$1)"; }
C="$SELF ctl"
# R11c addendum 5 (b): the pinned procinv (f0bd9745, byte-identical) reports a task caught mid-exit (past exit_mm(): its
# /proc/<pid>/exe is gone while its /proc dir is not) as UNINSPECTABLE, and the controller's needinv then dies 4 with
# "STOP <op>: inventory incomplete: rc=2, ..." before the op acts (every needinv of the ops this sequence calls comes
# before the op's first change; R11b exit 1: inventory-084846, pid 1995948); `state` then reports NOT KNOWN (rc 4, no
# status traffic sent) and `inventory` rc 4 with "END rc=2".  Exactly those outcomes get ONE bounded re-check: rc 4; no
# controller latch; this call's last l125.log line is that STOP / NOT KNOWN / inventory line of this op, with no other
# reason; every UNINSPECTABLE entry is an ENOENT of /proc/<its own pid>/exe, cmdline or environ; the first run took
# <= INVRACE_MAX_S.  Then 0.2 s, the controller's read-only `inventory` must be complete (rc 0 and "END rc=0"), and the op
# runs once more, its RESTART_S (if set) less the time already used; that run's rc is final (`inventory` prints only
# the run whose rc is returned).  Anything else returns the first rc unchanged (refused as before).  The
# procinv-internal fix stays a deferred debt of L125's file.
INVRACE_MAX_S=10
ctlop(){ env -u L125_ROOT -u L125_PROC -u L125_INV -u L125_TEST_REC_S L125_K="$K" L125_LANE=L126 "$CTLP" "$@"; }
invrace(){ # OP LINE: 0 if LINE is the controller's inventory-incomplete outcome of OP and every reason a /proc ENOENT
  local op=$1 l=$2 e es=() u re2 ts='^[0-9T:.Z-]+ '
  re2="^UNINSPECTABLE pid=([0-9]+) why=\\[Errno_2\\]_No_such_file_or_directory:_'/proc/([0-9]+)/(exe|cmdline|environ)'\$"
  case $op in
  state) [[ $l =~ ${ts}state:\ state\ (104|102):\ NOT\ KNOWN\ \(no\ status\ sent\):\ inventory\ incomplete:\ rc=2,\ last\ line\ \[END\ rc=2\],\ (UNINSPECTABLE\ [^\;]+(\;UNINSPECTABLE\ [^\;]+)*)\;\ $ ]] || return 1
         IFS=';' read -r -a es <<<"${BASH_REMATCH[2]}";;
  inventory) [[ $l =~ ${ts}inventory:\ inventory\ -\>\ ($K/inventory-[0-9.]+\.txt)\ rc=1$ ]] && [ -f "${BASH_REMATCH[1]}" ] || return 1
         u=${BASH_REMATCH[1]}; [ "$(tail -n 1 "$u")" = "END rc=2" ] && ! grep -q -E '^QDEV .* parse=ERR' "$u" || return 1
         mapfile -t es < <(grep '^UNINSPECTABLE' "$u");;
  *) [[ $l =~ ${ts}${op}:\ STOP\ ${op}:\ inventory\ incomplete:\ rc=2,\ last\ line\ \[END\ rc=2\],\ (UNINSPECTABLE\ .+)$ ]] || return 1
         IFS=';' read -r -a es <<<"${BASH_REMATCH[1]}";;
  esac
  [ "${#es[@]}" -ge 1 ] || return 1
  for e in "${es[@]}"; do [[ $e =~ $re2 ]] && [ "${BASH_REMATCH[1]}" = "${BASH_REMATCH[2]}" ] || return 1; done; return 0; }
ctlrun(){ # OP ARGS...: one controller call; the procinv mid-exit race above gets one bounded re-check and one re-run
  local op=${1:-} o r t0 el last f ir b=""
  o=$(stat -c %s "$K/l125.log" 2>/dev/null || echo 0); t0=$(date +%s)
  if [ "$op" = inventory ]; then b=$K/ctl-first-inventory-$(date -u +%Y%m%dT%H%M%S.%N).txt; ctlop "$@" > "$b"; r=$?
  else ctlop "$@"; r=$?; fi
  last=$(tail -c +$(( o + 1 )) "$K/l125.log" 2>/dev/null | tail -n 1)
  if ! { [ "$r" = 4 ] && [ ! -e "$PSTOP" ] && invrace "$op" "$last"; }; then [ -z "$b" ] || cat "$b"; return "$r"; fi
  el=$(( $(date +%s) - t0 ))   # diagnostics go to stderr: an inventory's stdout stays the inventory alone
  [ "$el" -le "$INVRACE_MAX_S" ] || { echo "ctl $op: a procinv mid-exit race after ${el} s (> ${INVRACE_MAX_S} s): no re-check, rc $r stands" >&2
    [ -z "$b" ] || cat "$b"; return "$r"; }
  echo "ctl $op: procinv mid-exit race [$last]${b:+ (first output kept in $b)}: one bounded re-check after 0.2 s" >&2
  sleep 0.2
  if [ -n "$b" ]; then echo "ctl $op: the inventory runs once more; its rc is final" >&2; ctlop "$@"; return $?; fi
  f=$K/ctl-recheck-$op-$(date -u +%Y%m%dT%H%M%S.%N).txt
  ctlop inventory > "$f" 2>&1; ir=$?
  [ "$ir" = 0 ] && grep -q -x 'END rc=0' "$f" || { echo "ctl $op: the re-check inventory is not complete (rc $ir, $f): rc $r stands" >&2; return "$r"; }
  echo "ctl $op: the re-check inventory is complete ($f); the op runs once more; its rc is final" >&2
  if [[ ${RESTART_S:-} =~ ^[0-9]+$ ]]; then el=$(( $(date +%s) - t0 + 1 )); RESTART_S=$(( RESTART_S - el )) ctlop "$@"
  else ctlop "$@"; fi; }
jcollect(){ # ARMDIR TAG: the bound PID's journal from this arm's restart slot, with the arm identity in its header
  local d=$1 p ps e q qs s f r; read -r p ps e q qs < "$d/arm.pin" || return 3; s=$(cat "$PD/arm-${d##*/}.slot") || return 3
  f="$d/journal-pid$p-$2.txt"
  { printf '# arm=%s pid=%s pstart=%s qemu=%s qstart=%s since=@%s (restart slot) collected=%s\n' "${d##*/}" "$p" "$ps" "$q" "$qs" "$s" "$(ts)"
    timeout 60 journalctl -q -o short-iso-precise --no-pager "_SYSTEMD_UNIT=$U102.service" "_PID=$p" --since "@$s"; } > "$f"; r=$?
  [ $r = 0 ] && [ "$(wc -l < "$f")" -gt 1 ] || { slog "jcollect $f: rc $r, $(wc -l < "$f") lines (collection failed, not an empty journal)"; return 3; }
  slog "jcollect: $f $(wc -l < "$f") lines"; }
c1chk(){ # ARMDIR PID INTID (R10 C1): the bound PID's INTx init and raise lines in its boot journal, and its ready record
  local d=$1 p=$2 i=$3 j ni nr h; j="$d/journal-pid$p-boot.txt"
  [[ $p =~ ^[0-9]+$ ]] && [[ $i =~ ^[0-9]+$ ]] && [ -f "$j" ] || { echo "C1: pid [$p] / INTID [$i] / journal $j"; return 1; }
  ni=$(grep -c -F "qdev-host[$p]: [uniq-vgpu-ml] intx_init OK, INTA# level (irq=intx, no MSI capability)" "$j")
  [ "$ni" -ge 1 ] 2>/dev/null || { echo "C1: no INTx-only init line of qdev-host[$p] in $j"; return 1; }
  nr=$(grep -c -E "qdev-host\[$p\]: \[uniq-vgpu-ml\] raise_irq #[0-9]+: intx asserts=[0-9]+ " "$j")
  [ "$nr" -ge 1 ] 2>/dev/null || { echo "C1: no INTx raise line of qdev-host[$p] in $j"; return 1; }
  h=$(python3 -I -c 'import json,re,sys
j=json.load(open(sys.argv[1])); p, i = int(sys.argv[2]), int(sys.argv[3]); hb = j.get("hb") if isinstance(j.get("hb"), str) else ""
ok = j.get("ok") is True and j.get("pid") == p and j.get("intid_expected") == i and (j.get("start") or {}).get("intid") == i \
    and re.match(r"^\S+ hb irqs=\d+ dropped=\d+ intx_fail_total=0 intx_fail_open=0 ", hb)
print(hb if ok else "ready.json is not this PID and INTID with a failure-free heartbeat"); sys.exit(0 if ok else 1)' "$d/ready.json" "$p" "$i" 2>&1) \
    || { echo "C1: $h"; return 1; }
  echo "init=$ni raise=$nr intid=$i hb=[$h]" > "$d/c1-route.n" || return 3; echo "C1: init=$ni raise=$nr intid=$i"; }

# ---- guest access (finding 4): the fence, the pinned window key, the delimited payload ----------------------------------------
gref(){ echo "REFUSE gx: $*" >&2; exit 3; }
khcheck(){ local fp ks l; read -r fp ks < "$KP" 2>/dev/null || return 1; l=$(cat "$KH" 2>/dev/null) || return 1
  [[ $l =~ ^$GIP\ ssh-ed25519\ [A-Za-z0-9+/]+=*$ ]] && [ "$(wc -l < "$KH")" = 1 ] && [ "$(sha "$KH")" = "$ks" ] \
    && [ "$(ssh-keygen -l -f "$KH" 2>/dev/null | awk '{print $2}')" = "$fp" ]; }
gid_check(){ local ip mac br nm o
  read -r ip mac br < "$GID" 2>/dev/null || gref "no pinned guest identity"
  o=$(timeout 10 qm config 102) || gref "qm config 102 failed"
  nm=$(sed -n 's/^net0: [a-z0-9]*=\([0-9A-Fa-f:]*\),bridge=\([a-z0-9]*\).*/\1 \2/p' <<<"$o")
  [ -n "$nm" ] && [ "$(tr 'A-F' 'a-f' <<<"$nm")" = "$mac $br" ] || gref "VM 102 net0 [$nm] is not the pinned [$mac $br]"
  timeout 5 ping -c 1 -W 2 "$ip" > /dev/null 2>&1 || true      # refreshes the neighbour entry only; the check follows
  o=$(timeout 5 ip neigh show "$ip" dev "$br") || gref "ip neigh failed"
  [ "$(awk '{for(i=1;i<=NF;i++) if($i=="lladdr") print tolower($(i+1))}' <<<"$o")" = "$mac" ] || gref "the neighbour of $ip on $br is not VM 102's $mac"; }
armlive(){ local p ps e q qs; read -r p ps e q qs < "$A/arm.pin" 2>/dev/null || return 1
  ushow "$U102" && [ "$UP" = "$p" ] && [ "$(pidstart "$p")" = "$ps" ] && [ "$(pidstart "$q")" = "$qs" ] && alive "$q"; }
gfence(){ local o
  [ ! -e "$PSTOP" ] || gref "the controller latch $PSTOP exists"
  [ "$1" = evidence ] || [ ! -e "$ISTOP" ] || gref "$ISTOP exists: no guest workload"
  cok || gref "a bound object changed"; claimok || gref "no live L126 claim"
  o=$(cat "$OWNERF" 2>/dev/null) || o="<missing>"; [ "$o" = 104 ] || gref "display-owner [$o], not 104"
  armlive || gref "the live 102 (gpu0r and QEMU) is not this arm's pin"
  gid_check; khcheck || gref "the window known_hosts is not the S0 pin"; }
keyseen(){ local f="$A/g/keyscan-$(date +%s%N).txt" r
  timeout 15 ssh-keyscan -T 10 -t ed25519 "$GIP" > "$f" 2>/dev/null; r=$?
  [ $r = 0 ] && [ "$(grep -c -E "^$GIP ssh-ed25519 " "$f")" = 1 ] || gref "host-key scan of $GIP rc=$r"
  [ "$(grep -E "^$GIP ssh-ed25519 " "$f")" = "$(cat "$KH")" ] || gref "VM 102 presents a host key other than the pinned $(cut -d' ' -f1 "$KP")"
  echo "KEY OK: VM 102 presents the pinned key $(cut -d' ' -f1 "$KP")"; }
# gssh TAG SECS CMD: payload in $A/g/TAG.payload (write-once), stderr TAG.err, the lines strictly between the markers in
# TAG.body; rc 0 only for ssh rc 0, BEGIN first, END last with the guest command's rc 0, exactly two marker lines
# R4 F1: timeout --foreground keeps ssh in the caller's process group and session (the step's or the monitor probe's),
# so cancelling that session ends the ssh client too.  R4 F6: the authenticated ssh round trip itself is timed here
# (TAG.ssh_ms), apart from the fence and the parse around it.
gssh(){ local t=$1 s=$2 c=$3 in=${4:-/dev/null} f r n e t0 ms; f="$A/g/$t"; [ ! -e "$f.payload" ] || gref "write-once: $f.payload exists"
  t0=$(date +%s%N)   # R11: an optional 4th argument is the session's stdin (only the halt passes $PWF; L117 gssh's form)
  timeout --foreground -k 5 "$s" ssh -F /dev/null -i "$GKEY" -o IdentitiesOnly=yes -o BatchMode=yes -o StrictHostKeyChecking=yes \
    -o UserKnownHostsFile="$KH" -o GlobalKnownHostsFile=/dev/null -o UpdateHostKeys=no -o HostKeyAlgorithms=ssh-ed25519 \
    -o CheckHostIP=no -o LogLevel=ERROR -o ConnectTimeout=10 "$GUSER@$GIP" "printf 'L126-BEGIN %s\n' '$t'; ( $c
); r=\$?; printf 'L126-END %s rc=%s\n' '$t' \"\$r\"" < "$in" > "$f.payload" 2> "$f.err"; r=$?
  ms=$(( ($(date +%s%N) - t0) / 1000000 )); echo "$ms" > "$f.ssh_ms" || return 3
  khcheck || gref "the window known_hosts changed during $t"
  n=$(wc -l < "$f.payload") || return 3; e=$(tail -n 1 "$f.payload")
  printf '%s gssh %s ssh_rc=%s ssh_ms=%s lines=%s end=[%s]\n' "$(ts)" "$t" "$r" "$ms" "$n" "$e" >> "$A/g/status.log" || return 3
  [ "$r" = 0 ] && [ "$(head -n 1 "$f.payload")" = "L126-BEGIN $t" ] && [ "$e" = "L126-END $t rc=0" ] \
    && [ "$(grep -c -E '^L126-(BEGIN|END) ' "$f.payload")" = 2 ] || { echo "gssh $t: ssh rc $r, end [$e]" >&2; return 3; }
  sed '1d;$d' "$f.payload" > "$f.body"; }
gx(){ local n=${1:-} e=${2:-} x lvl tag c prev=() hn ms pv
  case $n in keyseen|id|drv|irqgfx|irqmap|tools|pred|tfinal|tboot|errlog|wsrep|gstate|disklog|dset) lvl=evidence;; burst|sleep|wake|rt|uwake) lvl=work;;
    *) echo "gx: unknown action [$n]"; exit 2;; esac
  case $n in pred|tfinal|tboot|errlog|wsrep|disklog) [[ $e =~ ^[0-9]{9,11}$ ]] || { echo "gx $n: epoch [$e]"; exit 2; };; esac
  case $n in gstate) [[ $e =~ ^(boot|pre|exit-[0-9]{8}T[0-9]{6}Z-[0-9]+)$ ]] || { echo "gx gstate: mode [$e]"; exit 2; };;
    disklog) [[ ${3:-} =~ ^[0-9]{9,11}$ ]] || { echo "gx disklog: guest clock [${3:-}]"; exit 2; };; esac
  # R11: cycle 0 = the pre-measurement display cycle (sleep 0 / wake 0); uwake CB = cycle C, before its Burst or its
  # pre-Sleep capture
  case $n in burst|rt|sleep|wake|uwake) c=$e;; wsrep) c=${3:-};; *) c=1;; esac
  [[ $c =~ ^[12]$ ]] || { [ "$c" = 0 ] && [[ $n =~ ^(sleep|wake|rt)$ ]]; } || { [ "$n" = uwake ] && [[ $c =~ ^[12][bs]$ ]]; } || { echo "gx $n: cycle [$c]"; exit 2; }
  x=$(cat "$PD/arm-current" 2>/dev/null); case $x in A1|B1|A2|B2) A=$AD/$x;; *) gref "no current arm";; esac
  gfence "$lvl"
  case $n in
    gstate) # R4 F5 (L117 R5e iso-gstate): boot = this arm's boot after the settle; pre = the running (checked) boot of
            # this arm before the next restart; exit-<attempt> = the running boot before the exit's restart
      case $e in boot) case $x in B1) pv=A1;; A2) pv=B1;; B2) pv=A2;; *) pv="";; esac
          [ -z "$pv" ] && prev=() || { f=$AD/$pv/gstate-pre.json; [ -f "$f" ] || f=$AD/$pv/gstate-boot.json; prev=(--prevrec "$f"); };;
        *) prev=(--checked "$A/gstate-boot.json");; esac
      gssh "gstate-$e" 30 "$G_GSTATE" || exit 3; hn=$(date +%s)
      python3 -I "$MON" gstate --gmode "${e%%-*}" --body "$A/g/gstate-$e.body" --epoch0 "$(cat "$PD/arm-$x.slot")" --hostnow "$hn" \
        --guser "$GUSER" "${prev[@]}" --out "$A/gstate-$e.json";;
    # R5 F5: every class is qualified against the reviewed VM 102 list (A1 included; no unreviewed A1 baseline); the
    # APFS reload class only with hard stop yes (ARG 4, from the arm's joined restart / the prior obligation)
    disklog) [[ ${3:-} =~ ^[0-9]{9,11}$ ]] && [[ ${4:-} =~ ^(yes|no)$ ]] || { echo "gx disklog: gnow [${3:-}] hardstop [${4:-}]"; exit 2; }
      gssh disklog 120 "$(sed -e "s/@EPOCH@/$e/" -e "s/@GNOW@/$3/" <<<"$G_DISK")" && python3 -I "$MON" disklog --body "$A/g/disklog.body" \
        --err "$A/g/disklog.err" --hardstop "$4" --since "$e" --gnow-epoch "$3" --classes-out "$A/disk-classes.txt" --out "$A/disklog.json";;
    # R5 F6: both boot-wide queries are credited only from the authenticated boot epoch to a later cutoff, with their
    # captured stderr checked for a partial read; the final cutoff must also follow the boot-wide query's cutoff
    # R6 F4: each is bound to the arm's authenticated boot (guest-id.json: boot epoch and UUID read in the same query)
    tboot) gssh tboot 120 "${G_TFINAL//@EPOCH@/$e}" && python3 -I "$MON" logcount --gnow --body "$A/g/tboot.body" \
              --err "$A/g/tboot.err" --boot-epoch "$e" --idrec "$A/guest-id.json" --pat 'Host command timeout' --max 0 --since "$e" --self-pred "$C4_PRED" --proc kernel --strict --out "$A/c4-boot.json";;
    keyseen) keyseen;;
    id) for f in "$AD"/*/guest-id.json; do [ -f "$f" ] && [ "$f" != "$A/guest-id.json" ] && prev+=(--prev "$f"); done
        gssh id 30 "$G_ID" && python3 -I "$MON" gid --body "$A/g/id.body" --build "$(pv GUEST_BUILD)" \
          --mac "$(cut -d' ' -f2 "$GID")" "${prev[@]}" --out "$A/guest-id.json" --epoch-out "$A/guest-boot-epoch";;
    drv) gssh drv 60 "$G_DRV" && python3 -I "$MON" drv --body "$A/g/drv.body" --pin "$K/guest-drv.pin" --out "$A/guest-drv.json";;
    irqgfx) gssh irqgfx 60 "$G_IRQGFX";;
    irqmap) gssh irqmap 60 "$G_IRQMAP" && python3 -I "$MON" irqs --gfx "$A/g/irqgfx.body" --map "$A/g/irqmap.body" \
              --pin "$K/guest-irqs.pin" --out "$A/guest-irqs.json";;
    tools) gssh tools 60 "$G_TOOLS" && python3 -I "$MON" tools --body "$A/g/tools.body" --pin "$K/guest-tools.pin" --out "$A/guest-tools.json";;
    # R8 (b): the owner's display and lock settings as this boot has them (read-only, as GUSER, no credential)
    dset) gssh dset 30 "$G_DSET" && python3 -I "$MON" dset --body "$A/g/dset.body" --guser "$GUSER" --lock "$(lockstate "$A/g/dset.body")" --out "$A/guest-dset.json";;
    pred) gssh pred 120 "${G_PRED//@EPOCH@/$e}" && python3 -I "$MON" logcount --body "$A/g/pred.body" --pat "$PRED_LINE" \
            --proc kernel --min 1 --out "$A/guest-pred.json";;
    tfinal) pc=$(python3 -I -c 'import json,sys; print(int(json.load(open(sys.argv[1]))["cutoff_guest_epoch"]))' "$A/c4-boot.json") || exit 3
      gssh tfinal 120 "${G_TFINAL//@EPOCH@/$e}" && python3 -I "$MON" logcount --gnow --body "$A/g/tfinal.body" \
              --err "$A/g/tfinal.err" --boot-epoch "$e" --idrec "$A/guest-id.json" --prior-cutoff "$pc" --pat 'Host command timeout' --max 0 --since "$e" --self-pred "$C4_PRED" --proc kernel --strict --out "$A/c4-final.json";;
    errlog) gssh errlog 150 "${G_ERRLOG//@EPOCH@/$e}" && python3 -I "$MON" errclasses --body "$A/g/errlog.body" --out "$A/errlog-classes.json";;
    wsrep) gssh "wsrep$c" 60 "${G_WSREP//@EPOCH@/$e}" && python3 -I "$MON" wsrep --body "$A/g/wsrep$c.body" --out "$A/wake$c-wsrep.json";;
    burst) x="${G_BURST//@SECS@/$BURST_S}"; echo "guest alarm at $(( $(date +%s) + BURST_S + 15 )) (in-guest bound $(( BURST_S + 15 )) s)" > "$A/g/burst$c.bound" || exit 3
      gssh "burst$c" $(( BURST_S + 30 )) "${x//@CAP@/$(( BURST_S + 15 ))}" \
             && [[ $(tail -n 1 "$A/g/burst$c.body") =~ ^BURST_DONE\ n=[1-9][0-9]*$ ]] \
             || { echo "gx burst: no successful workload terminal [$(tail -n 1 "$A/g/burst$c.body" 2>/dev/null)]" >&2; exit 3; };;
    sleep) gssh "sleep$c" 30 "$G_SLEEP";;
    wake) gssh "wake$c" 30 "$G_WAKE";;
    rt) gssh "rt$c" 10 "$G_RT" || exit 3; ms=$(cat "$A/g/rt$c.ssh_ms")   # R4 F6: the round trip itself, gated
        [[ $ms =~ ^[0-9]+$ ]] && [ "$ms" -le "$RT_MAX_MS" ] || { echo "gx rt: the authenticated ssh round trip took ${ms} ms (> ${RT_MAX_MS} ms)" >&2; exit 3; }
        # R11 (consultation H9): the same session reads the boot identity; a guest panic auto-reboots inside the same
        # QEMU process, so a boot other than gx id's authenticated boot is caught here (at each wake), not at tfinal
        x=$(python3 -I -c 'import json,sys; j=json.load(open(sys.argv[1])); assert j["ok"] is True; print(j["boot_uuid"].upper())' "$A/guest-id.json") \
          && [ "$(grep -c '' "$A/g/rt$c.body")" = 1 ] && [ "$(tr 'a-f' 'A-F' < "$A/g/rt$c.body")" = "$x" ] \
          || { echo "gx rt: the running boot [$(head -c 80 "$A/g/rt$c.body")] is not the arm's authenticated boot [$x]" >&2; exit 3; }
        echo "ssh_rt_ms=$ms bootuuid=$x";;
    uwake) gssh "uwake$c" 30 "$G_UWAKE";;                  # R11 (H3): a recorded user-activity wake (caffeinate -u -t 2)
  esac; }

# ---- R11: the clean in-guest halt (port of L117's ruled iso-halt, l117-icons-arm.sh R5o f4e89092 lines 850-917) ----------
# ghalt [exit ATTEMPT]: the current arm's checked boot halted from inside the guest, before the next arm's restart (arm
# mode) or before the exit's guarded stop (exit mode).  Adapted to this sequence only in its names: the arm is
# phase/arm-current, the checked boot is that arm's BOOT PASS line (bootok), the guest call is gssh with $PWF as stdin,
# the controller call is this sequence's checked `ctl halted`.  The steps and outcomes are L117's:
# 1. Boot identity first: the guest call checks, before anything else, that the running boot is this arm's checked boot
#    (arm: its BOOT PASS; exit: that PASS, else its sampled boot record); otherwise nothing is scheduled.
# 2. The same call schedules /sbin/shutdown -h now through sudo -S ($PWF on stdin; never printed), detached with a 3 s
#    delay so that the reply's END marker precedes the halt.
# 3. VM 102 stopped is awaited (read-only qm status, <= HALT_S), then its 102-gpu0r gone and qmeventd's cleanup since the
#    request (<= HSETTLE_S), then the controller's observation-only "halted EPOCH" re-stages 102 to "absent": CLEAN; the
#    next restart takes its stopped branch (stop record "not submitted", join hard-stop: no).
# 4. VM 102 still running at the bound, or nothing scheduled: FALLBACK, recorded, rc 0: the controller's restart then runs
#    its ACPI -> qm stop path unchanged (hard-stop yes; R9's rules apply).
# 5. VM 102 stopped but not re-stageable (no cleanup, a 102 server left, halted refused): a STOP in both modes.  Arm mode:
#    a running boot other than the arm's checked boot, another presented host key or no guest.pw is a STOP.  Exit mode:
#    every other failure is a FALLBACK with rc 0.
ghalt(){ local XM=${1:-} XA=${2:-} x CB O E gr RP T0 S ST T1 HJ P CL KS HC hr kr m TG
  if [ -n "$XM" ]; then [ "$XM" = exit ] && [[ $XA =~ ^[0-9]{8}T[0-9]{6}Z-[0-9]+$ ]] || { echo "usage: ghalt | ghalt exit ATTEMPT"; return 2; }; fi
  [[ $HALT_S =~ ^[0-9]+$ ]] && [ "$HALT_S" -ge 1 ] && [ "$HALT_S" -le 120 ] && [[ $HSETTLE_S =~ ^[0-9]+$ ]] && [ "$HSETTLE_S" -ge 1 ] \
    && [ "$HSETTLE_S" -le 60 ] || { echo "STOP ghalt: bounds HALT_S $HALT_S / HSETTLE_S $HSETTLE_S are not 1..120 / 1..60 s"; return 4; }
  x=$(cat "$PD/arm-current" 2>/dev/null); case $x in A1|B1|A2|B2) A=$AD/$x;; *) echo "STOP ghalt: no current arm [$x]"; return 4;; esac
  TG=halt${XM:+-exit-$XA}; O="$A/$TG.txt"; [ ! -e "$O" ] || { echo "STOP ghalt: write-once: $O exists"; return 4; }
  hfb(){ printf 'halt=FALLBACK arm=%s mode=%s bootuuid=%s requested=%s reason=[%s] next=[the controller restart: ACPI request, then qm stop at its expiry; hard-stop yes; R9 rules apply] at=%s\n' \
      "$x" "${XM:-arm}" "${CB:-none}" "${E:-none}" "$1" "$(date +%s)" > "$O" || { echo "STOP ghalt: write $O"; return 4; }
    slog "ghalt $x ${XM:-arm}: FALLBACK: $1"; echo "HALT FALLBACK: $1"; return 0; }
  if [ "$XM" = exit ]; then m=$( (gfence evidence) 2>&1 ) || { hfb "the guest fence failed [$m]: no halt requested"; return $?; }
  else gfence evidence; fi
  CB=""; bootok "$x" && CB=$(sed -n 's/^BOOT PASS arm=[A-Z0-9]* bootuuid=\([0-9A-F-]*\) .*/\1/p' "$A/boot-pass.txt")
  if [ -z "$CB" ]; then [ "$XM" = exit ] || { echo "STOP ghalt: no BOOT PASS for arm $x: the boot to halt is not identified"; return 4; }
    # exit mode after an earlier STOP: the sampled boot (gstate-boot.json), else the authenticated boot of gx id
    # (guest-id.json ok: the pinned key's session read kern.bootsessionuuid); the guest call below re-checks it in-guest
    CB=$(python3 -I -c 'import json,sys; print(json.load(open(sys.argv[1]))["bootuuid"])' "$A/gstate-boot.json" 2>/dev/null) \
      || CB=$(python3 -I -c 'import json,sys; j=json.load(open(sys.argv[1])); assert j["ok"] is True; print(j["boot_uuid"])' "$A/guest-id.json" 2>/dev/null) \
      || { hfb "no checked, sampled or authenticated boot of arm $x: nothing to identify, no halt requested"; return $?; }; fi
  [[ $CB =~ ^[0-9A-Fa-f]{8}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{12}$ ]] || { echo "STOP ghalt: the recorded boot [$CB] is not a UUID"; return 4; }
  if ! { [ -f "$PWF" ] && [ ! -L "$PWF" ] && [ "$(stat -c '%a %U' "$PWF")" = "600 $PWOWNER" ]; }; then
    [ "$XM" = exit ] && { hfb "$PWF missing or not $PWOWNER 0600: no halt requested"; return $?; }
    echo "REFUSE ghalt: $PWF missing or not $PWOWNER 0600"; return 3; fi
  [ "$(timeout 10 qm status 102 2>/dev/null)" = "status: running" ] || { [ "$XM" = exit ] && { hfb "VM 102 is not running: nothing to halt"; return $?; }
    echo "STOP ghalt: VM 102 is not running before the halt request"; return 4; }
  HC="u=\$(/usr/sbin/sysctl -n kern.bootsessionuuid); echo \"pre bootuuid=\$u\"
if [ \"\$u\" = '$CB' ]; then
sudo -S -p '' /bin/sh -c 'nohup /bin/sh -c \"sleep 3; /sbin/shutdown -h now\" > /dev/null 2>&1 < /dev/null & echo \"op halt-scheduled rc=\$?\"'
else echo 'pre FAILED: not the checked boot; nothing scheduled'; false; fi"
  # the presented key, just before the password-bearing call (keyseen's checks; a failed scan is a FALLBACK, not a STOP:
  # an unresponsive guest is what the controller's stop path is for; a different key sends nothing: STOP in an arm)
  KS="$A/g/keyscan-$TG.txt"; timeout 15 ssh-keyscan -T 10 -t ed25519 "$GIP" > "$KS" 2>/dev/null; kr=$?
  [ $kr = 0 ] && [ "$(grep -c -E "^$GIP ssh-ed25519 " "$KS")" = 1 ] || { hfb "host-key scan of $GIP rc=$kr: the guest does not answer; no halt requested"; return $?; }
  if [ "$(grep -E "^$GIP ssh-ed25519 " "$KS")" != "$(cat "$KH")" ]; then
    [ "$XM" = exit ] && { hfb "VM 102 presents a host key other than the pinned one: nothing sent"; return $?; }
    echo "STOP ghalt: VM 102 presents a host key other than the pinned $(cut -d' ' -f1 "$KP"): nothing sent"; return 4; fi
  E=$(date +%s); gssh "$TG" 30 "$HC" "$PWF"; gr=$?
  if grep -q -x 'pre FAILED: not the checked boot; nothing scheduled' "$A/g/$TG.payload" 2>/dev/null; then
    m=$(sed -n 's/^pre bootuuid=//p' "$A/g/$TG.payload" | head -n 1)
    [ "$XM" = exit ] && { hfb "the running boot [$m] is not arm $x's boot $CB: nothing scheduled"; return $?; }
    echo "STOP ghalt: the running boot [$m] is not the arm's checked boot $CB: nothing scheduled"; return 4; fi
  if [ $gr = 0 ] && grep -q -x "pre bootuuid=$CB" "$A/g/$TG.body" && grep -q -x 'op halt-scheduled rc=0' "$A/g/$TG.body"; then RP="scheduled"
  # R11 (consultation, L117 failure modes): a COMPLETE reply (its END line) without the scheduled line = the guest did
  # not schedule the halt (a refused sudo: wrong or changed password): fall back at once, no HALT_S wait
  elif grep -q -E "^L126-END $TG rc=[0-9]+\$" "$A/g/$TG.payload" 2>/dev/null && ! grep -q -x 'op halt-scheduled rc=0' "$A/g/$TG.payload"; then
    hfb "the guest's reply is complete ($(grep -E "^L126-END $TG rc=" "$A/g/$TG.payload")) without 'op halt-scheduled rc=0' (sudo refused?): nothing scheduled"; return $?
  # a reply cut before its END line (ssh latency against the 3 s delay): unconfirmed; the stop wait below decides
  else RP="reply incomplete (gssh rc $gr; $TG.payload/.err): halt request unconfirmed"; fi
  T0=$(date +%s); S=""
  while :; do S=$(timeout 10 qm status 102 2>/dev/null); [ "$S" = "status: stopped" ] && break
    [ $(( $(date +%s) - T0 )) -lt "$HALT_S" ] || break; sleep 2; done
  [ "$S" = "status: stopped" ] || { hfb "VM 102 [${S:-unknown}] not stopped within $HALT_S s of the halt request ($RP)"; return $?; }
  ST=$(( $(date +%s) - E ))
  T1=$(date +%s); HJ="$A/g/$TG.journal"; P=x; CL=no
  while :; do P=$(systemctl show -p MainPID --value "$U102" 2>/dev/null) || P=x
    timeout 30 journalctl -q -o short-iso-precise --no-pager --since "@$E" > "$HJ" 2>/dev/null && grep -q 'Finished cleanup for 102' "$HJ" && CL=yes
    [ "$P" = 0 ] && [ "$CL" = yes ] && break
    [ $(( $(date +%s) - T1 )) -lt "$HSETTLE_S" ] || { echo "STOP ghalt $x: VM 102 stopped ${ST} s after the halt request, but 102-gpu0r MainPID [$P] / qmeventd cleanup [$CL] not settled within $HSETTLE_S s: not re-stageable"; return 4; }
    sleep 2; done
  slog "ghalt: ctl halted $E"; timeout -k 5 120 "$SELF" ctl halted "$E"; hr=$?; slog "ghalt: ctl halted rc=$hr"
  [ $hr = 0 ] || { echo "STOP ghalt $x: VM 102 stopped ${ST} s after the halt request, but the controller's halted $E rc=$hr: 102.stage not re-staged"; return 4; }
  printf 'halt=CLEAN arm=%s mode=%s bootuuid=%s requested=%s reply=[%s] stopped_after_s=%s cleanup=yes restaged=absent at=%s\n' \
    "$x" "${XM:-arm}" "$CB" "$E" "$RP" "$ST" "$(date +%s)" > "$O" || { echo "STOP ghalt: write $O"; return 4; }
  slog "ghalt $x ${XM:-arm}: CLEAN: boot $CB halted from inside the guest, VM 102 stopped ${ST} s after the request, 102 re-staged absent"
  echo "HALT CLEAN: arm $x boot $CB, VM 102 stopped ${ST} s after the request"; }

# ---- restart attribution and the stand handoff (R4 F5) -------------------------------------------------------------------
# Ported from L117 R5e l117-icons-seq.sh (sha 4a708d85..., rstep/pubpend/restored; ruling 101325Z conditions 2 and 4,
# 104945Z findings 2 and 4), adapted to this sequence's bounded session steps and JSON guest-state records.
# rstep PRE STRICT CAP CMD: one controller restart, joined to exactly the restart dir it created (the set before and after
# the call: the SOLE new dir), before any triage (a call that fails after it submitted qm stop keeps its evidence):
# the pre-read guest state PRE attached and compared byte for byte (needed when the running branch ran: qm-shutdown.txt);
# the restart's stop record and shutdown/stop receipts; the shared outputs the next call overwrites, each labelled by its
# pre-call identity (produced by this call / carried / unavailable); this call's lines of l125.log and state.log.
# STRICT=1 (arms): an unattached or failed pre-read, or an unjoinable result, is a STOP; STRICT=0 (exit): recorded, no
# fallback credit.  In the exit phase the hard-stop obligation is published into both handoffs right after the join.
rstep(){ local pre=$1 strict=$2 cap=$3; shift 3; local cmd="$*"
  if [ "$DRY" = 1 ]; then printf '[cap %ss m] %s\n' "$cap" "$cmd"; printf 'JOIN restart evidence: sole new restart dir, labelled shared outputs; pre-read %s; strict %s\n' "${pre:--}" "$strict"
    [ "$PH" != exit ] || echo "EXIT PUBLISH the hard-stop obligation into $SS1 and $SS2 (the plan's pub step, inside avail, before any later exit step)"; return 0; fi
  cok || triage "a bound object changed (before: $cmd)"
  local r J SD sb sa new n rc rd="" o1 o2 jf=0 f i a u T0 SR HSC ACPI TERM RID="" WHY
  local -a SHF PREID
  r=$(cat "$K/current-run" 2>/dev/null) && [ -d "$r" ] || triage "no current controller run (before: $cmd)"
  J=$PD/join-$PH${ARG:+-$ARG}-$(date -u +%Y%m%dT%H%M%SZ)-$$.txt; LASTJOIN=$J
  scan(){ [ -e "$r/restarts" ] || return 0; find "$r/restarts" -mindepth 1 -maxdepth 1 -type d -name 'restart-*' > "$1" || return 3; LC_ALL=C sort -o "$1" "$1"; }
  idn(){ [ -e "$1" ] || { echo absent; return 0; }; echo "$(stat -c '%i %s %y' "$1") $(sha256sum < "$1" | cut -c1-16)"; }
  SHF=("$r/guard.obs" "$r/guard.end" "$r/restart-journal.txt" "$r/restart-out.txt" "$r/probe-journal.txt" "$K/102.stage" "$K/PANEL.STOP")
  : > "$J.before" || triage "the join scan file cannot be written (before: $cmd)"
  scan "$J.before"; sb=$?; [ $sb = 0 ] || triage "the restart-dir scan before the call failed (rc $sb); nothing called"
  for i in "${!SHF[@]}"; do PREID[$i]=$(idn "${SHF[$i]}"); done
  o1=$(stat -c %s "$K/l125.log" 2>/dev/null || echo 0); o2=$(stat -c %s "$K/state.log" 2>/dev/null || echo 0); T0=$(date +%s)
  INFLIGHT="phase $PH${ARG:+ $ARG} call [$cmd] at $(ts), join $J"
  runstep "$cap" m "$cmd"; rc=$RRC; WHY=$RWHY
  : > "$J.after" && scan "$J.after"; sa=$?
  # R5 F5 (L117 R5f): the comparison's own status is recorded; a failed comparison is never read as "nothing new"
  new=$(LC_ALL=C comm -13 "$J.before" "$J.after"); cr=$?; new=$(printf '%s\n' "$new" | sed '/^$/d'); n=$(printf '%s\n' "$new" | grep -c .)
  { echo "join $(ts) phase=$PH arm=${ARG:--} cmd=[$cmd] rc=$rc${WHY:+ cut=[$WHY]}"; echo "call epoch: $T0"; echo "dirs before: [$(paste -sd' ' "$J.before")]"
    echo "dirs after (scan rc $sa): [$(paste -sd' ' "$J.after" 2>/dev/null)]"; echo "new: $n [$(echo $new)] (comparison rc $cr)"; } > "$J" || triage "the join record $J cannot be written (rc of the call: $rc)"
  if [ "$sa" != 0 ]; then echo "JOIN FAILED: the restart-dir scan after the call failed (rc $sa); nothing attributed; no fallback credit" >> "$J"; jf=1; n=x
  elif [ "$cr" != 0 ]; then echo "JOIN FAILED: the directory-set comparison failed (rc $cr); nothing attributed; no fallback credit" >> "$J"; jf=1; n=x
  elif [ "$n" = 1 ]; then rd=$new; RID=$(basename "$rd"); echo "restart: $RID" >> "$J"
  elif [ "$n" = 0 ]; then echo "no new restart dir: the controller ended before its capture setup, where it records 'nothing submitted to VM 102' (rc=$rc)" >> "$J"; [ "$rc" != 0 ] || jf=1
  else echo "JOIN FAILED: $n new restart dirs; nothing attributed; no fallback credit" >> "$J"; jf=1; fi
  if [ -n "$rd" ]; then SD=$rd/l126-join; else SD=${J%.txt}.d; fi
  mkdir "$SD" && mkdir "$SD/carried" || { echo "SNAPSHOT DIR FAILED: $SD" >> "$J"; jf=1; }
  for i in "${!SHF[@]}"; do f=${SHF[$i]}; a=$(idn "$f")
    if [ "$a" = absent ]; then
      if [ "${PREID[$i]}" = absent ]; then echo "item $(basename "$f"): unavailable (absent before and after the call)" >> "$J"
      else echo "item $(basename "$f"): unavailable (removed by this call; before: ${PREID[$i]})" >> "$J"; fi
    elif [ "$a" = "${PREID[$i]}" ]; then
      if cp -p "$f" "$SD/carried/$(basename "$f")" && cmp -s "$f" "$SD/carried/$(basename "$f")"; then echo "item $(basename "$f"): carried (identity unchanged since before the call: $a) -> carried/" >> "$J"
      else echo "item $(basename "$f"): carried, COPY FAILED" >> "$J"; jf=1; fi
    else
      if cp -p "$f" "$SD/$(basename "$f")" && cmp -s "$f" "$SD/$(basename "$f")"; then echo "item $(basename "$f"): produced by this call (before: ${PREID[$i]}; after: $a)" >> "$J"
      else echo "item $(basename "$f"): produced by this call, COPY FAILED" >> "$J"; jf=1; fi
    fi; done
  for f in l125.log:$o1 state.log:$o2; do i=${f#*:}; f=${f%%:*}
    if [ ! -e "$K/$f" ]; then echo "item $f: unavailable (absent)" >> "$J"
    elif [ "$(stat -c %s "$K/$f")" -lt "$i" ]; then echo "item $f: unavailable (the file shrank during the call)" >> "$J"; jf=1
    elif tail -c +$((i + 1)) "$K/$f" > "$SD/$f.lines"; then echo "item $f: produced by this call ($(grep -c '' "$SD/$f.lines") appended lines) -> $f.lines" >> "$J"
    else echo "item $f: COPY FAILED" >> "$J"; jf=1; fi; done
  SR=""; [ -z "$rd" ] || SR=$(cat "$rd/stop" 2>/dev/null)
  case $n:$SR in
    1:"not submitted") HSC="no (stop record: not submitted)";;
    1:"submitted: qm stop 102 rc=0") HSC="yes (stop record: submitted, rc 0)";;
    1:intent*) HSC="possible (stop record: intent only, no submission recorded)";;
    1:attempted*) HSC="possible (stop record: attempted, submission/outcome unverified)";;
    0:*) HSC="no (no restart dir: nothing submitted)";;
    *) HSC="unknown (unattributed or no stop record [$SR])";; esac
  [ "$n:$rc" != 0:0 ] || HSC="unknown (controller rc 0 but no new restart dir)"
  if [ -n "$RID" ] && grep -q -F "$RID: qm shutdown 102 --timeout" "$SD/l125.log.lines" 2>/dev/null; then ACPI="made [$(grep -m1 -F "$RID: qm shutdown 102 --timeout" "$SD/l125.log.lines" | cut -c1-200)]"
  elif [ -n "$rd" ] && [ -e "$rd/qm-shutdown.txt" ]; then ACPI="capture setup observed; submission unverified (the receipt is opened before the gate; no '$RID: qm shutdown 102 --timeout' progress line in this call's log lines)"
  elif [ -n "$rd" ]; then ACPI="none (no running branch)"; else ACPI="unknown (unattributed)"; fi
  # R5 F5 (L117 R5f): the terminal is credited only from this call's own RID-bound terminal line
  TERM="NOT confirmed (controller rc $rc${RID:+, $RID}; no '$RID stop record [' terminal line)"
  if [ "$rc" = 0 ] && [ -n "$RID" ] && grep -F "$RID stop record [" "$SD/l125.log.lines" 2>/dev/null | grep -q -E '(restart stopped: VM 102 stopped|restart: done)'; then
    TERM="confirmed by the controller terminal line of $RID [$(grep -F "$RID stop record [" "$SD/l125.log.lines" | grep -E '(restart stopped: VM 102 stopped|restart: done)' | tail -n 1 | cut -c1-200)]"; fi
  { echo "stop record: [${SR:-none}]"; echo "hard-stop: $HSC"; echo "ACPI request: $ACPI"; echo "VM 102 terminal: $TERM"
    echo "receipts: shutdown [$(tail -n 1 "$rd/qm-shutdown.txt" 2>/dev/null || echo none)] stop [$(tail -n 1 "$rd/qm-stop.txt" 2>/dev/null || echo none)]"; } >> "$J"
  if [ -n "$pre" ] && [ -e "$pre" ]; then
    echo "pre-read identity: $pre sha=$(sha256sum < "$pre" | cut -c1-16) read=$(stat -c %Y "$pre") age_at_call=$(( T0 - $(stat -c %Y "$pre") ))s" >> "$J"
    cp -p "$pre" "$SD/pre-read.json" && cmp -s "$pre" "$SD/pre-read.json" || { echo "PRE-READ COPY FAILED" >> "$J"; jf=1; }; fi
  if [ -n "$rd" ] && [ -e "$rd/qm-shutdown.txt" ]; then   # capture setup reached: an ACPI request and a hard stop were possible
    if [ -n "$pre" ] && [ -e "$pre" ] && cp -n "$pre" "$rd/guest-state-before.json" && cmp -s "$pre" "$rd/guest-state-before.json"; then
      if grep -q '"ok": true' "$pre" && grep -q '"witness":' "$pre"; then echo "pre-read attached and compared: $pre [$(grep -o -E '"(witness|bootuuid|finder_session)": [^,]*' "$pre" | paste -sd' ')]" >> "$J"
        # R6 F3: the pre-stop boot in the form the next S0 reads (pending: bootuuid=)
        u=$(python3 -I -c 'import json,re,sys; u=json.load(open(sys.argv[1]))["bootuuid"]; assert re.fullmatch(r"[0-9A-F]{8}(-[0-9A-F]{4}){3}-[0-9A-F]{12}", u); print(u)' "$pre" 2>/dev/null) \
          && echo "pre-stop boot: bootuuid=$u" >> "$J" || echo "pre-stop boot: unknown (no boot UUID in the attached pre-read)" >> "$J"
      elif grep -q '"observation": "UNAVAILABLE"' "$pre"; then echo "PRE-READ UNAVAILABLE (recorded before the call, attached: [$(head -c 240 "$pre" | tr '\n' ' ')]): no fallback credit for this invocation" >> "$J"; jf=1
      else echo "PRE-READ FAILED (attached: [$(head -c 240 "$pre" | tr '\n' ' ')]): no fallback credit for this invocation" >> "$J"; jf=1; fi
    else echo "PRE-READ UNAVAILABLE OR NOT ATTACHED [${pre:-none}]: no fallback credit for this invocation" >> "$J"; jf=1; fi
  elif [ -n "$rd" ]; then echo "no running branch (no qm-shutdown receipt): no ACPI request and no hard stop in this invocation" >> "$J"
  elif [ -n "$pre" ]; then echo "pre-read retained, not attached (no attributed restart dir)" >> "$J"; fi
  # R5 F5 (L117 R5f): the body is attached and compared first; the ONE verdict line is written last
  if ! { cp -p "$J" "$SD/join-body.txt" && cmp -s "$J" "$SD/join-body.txt"; }; then echo "JOIN BODY ATTACHMENT FAILED ($SD/join-body.txt)" >> "$J"; jf=1; fi
  echo "join result: $([ $jf = 0 ] && echo complete || echo INCOMPLETE) (strict=$strict)" >> "$J" || jf=1
  INFLIGHT=""
  # R6 F2: the exit publication is the plan's pub step: it runs inside avail (the caps of the exit steps after it kept)
  if [ "$PH" = exit ]; then xat pub; XPUB="exit attempt $J"; pubstep "$XPUB" w7 avail "$XC_PUB" || triage "the exit's hard-stop obligation could not be written into both STAND-STATE files (rc $RRC; $J)"; fi
  [ -z "$WHY" ] || triage "$WHY (restart evidence joined first: $J)"
  [ "$rc" = 0 ] || triage "$cmd -> rc $rc (restart evidence joined first: $J)"
  [ "$jf" = 0 ] || [ "$strict" = 0 ] || triage "the restart evidence join is incomplete: $J"; }
bootok(){ # ARM [JOIN]: R5 F5: that arm's ONE-line boot-check terminal (monitor bootpass), bound to its joined restart
  # (JOIN, when given, must be the very join it names) and still hashing to the join, boot and disk-log records it names
  local f=$AD/$1/boot-pass.txt l
  [ -f "$f" ] && [ "$(grep -c '' "$f")" = 1 ] || return 1; l=$(cat "$f")
  local re="^BOOT PASS arm=$1 bootuuid=[0-9A-F-]{36} boot=[0-9]+ restart=restart-[0-9]{8}T[0-9]{6}Z-[0-9]+ call=[0-9]+ join=([^ ]+) join_sha=([0-9a-f]{64}) gstate_sha=([0-9a-f]{64}) disklog_sha=([0-9a-f]{64}) id_sha=([0-9a-f]{64}) hardstop=(yes|no) prior=[^ ]+ prior_boots=[^ ]+$"
  [[ $l =~ $re ]] || return 1
  [ -z "${2:-}" ] || [ "${BASH_REMATCH[1]}" = "$2" ] || return 1
  [ "$(sha256sum < "${BASH_REMATCH[1]}" | cut -c1-64)" = "${BASH_REMATCH[2]}" ] \
    && [ "$(sha256sum < "$AD/$1/gstate-boot.json" | cut -c1-64)" = "${BASH_REMATCH[3]}" ] \
    && [ "$(sha256sum < "$AD/$1/disklog.json" | cut -c1-64)" = "${BASH_REMATCH[4]}" ] \
    && [ "$(sha256sum < "$AD/$1/guest-id.json" | cut -c1-64)" = "${BASH_REMATCH[5]}" ]; }
# R6 F3: the inherited obligation is discharged only by A1's exact receipt line (a1-receipt.txt, which carries A1's
# verified BOOT PASS line) read back from BOTH handoffs; a local boot-pass alone discharges nothing
a1disch(){ local r=$AD/A1/a1-receipt.txt
  bootok A1 && [ "$(grep -c '' "$r" 2>/dev/null)" = 1 ] && grep -q -F -f "$AD/A1/boot-pass.txt" "$r" \
    && grep -q -x -F -f "$r" "$SS1" && grep -q -x -F -f "$r" "$SS2"; }
pubpend(){ # CONTEXT [w7]: the pending-boot obligations of this window, and an undischarged prior one, into BOTH handoffs.
  # A join is pending when its hard-stop class is yes, possible or unknown, unless it is an arm restart whose arm then
  # passed the boot check (bootok).  R6 F3: the prior obligation read at S0 stays pending, with its RIDs and pre-stop
  # boots (bootuuid=), until A1's receipt is read back from both handoffs (a1disch); an unreadable S0 record after a
  # claim publishes a fail-closed UNKNOWN obligation (R7 F2: the next S0's pending refuses it whatever restart IDs
  # the same line names, e.g. the joined exit terminal's; the coordinator reconciles both handoffs first)
  local ctx=$1 mode=${2:-} f a RID SR HSC ACPI TERM CON PSB HS="" ALL="" LINE W7T="" pr prid pbu
  [ "$DRY" = 1 ] && return 0
  pr=$(python3 -I -c 'import json,sys; j=json.load(open(sys.argv[1])); assert j["ok"] is True and isinstance(j["pending"], bool); print(("PENDING " + " ".join(j["restart_ids"]) + "|" + " ".join("bootuuid=" + u for u in j.get("prior_bootuuids") or [])) if j["pending"] else "NONE")' "$K/prior-pending.json" 2>/dev/null) || pr=UNREADABLE
  case $pr in
    PENDING*) prid=${pr#PENDING }; prid=${prid%%|*}; pbu=${pr#*|}
      a1disch || HS="$HS prior (read at S0 from both handoffs) VM 102 hard stop(s) $prid: pre-stop boot(s) ${pbu:-unknown (none recorded in the prior handoff)}; boot check not yet discharged (A1's receipt is not read back from both handoffs);";;
    NONE) ;;
    *) if [ -e "$PD/claim.done" ] || [ -s "$K/lock.claim" ]; then
         HS="$HS prior obligation UNKNOWN: the S0 pending record $K/prior-pending.json is unreadable or not ok after the claim; every obligation of the earlier handoffs stays pending;"; fi;;
  esac
  for f in "$PD"/join-*.txt; do [ -r "$f" ] || continue; ALL="$ALL $(basename "$f")"
    HSC=$(sed -n 's/^hard-stop: //p' "$f" | head -n 1); case $HSC in no*) continue;; esac
    a=$(sed -n '1s/^join .* phase=arm arm=\([A-Z][0-9]\) .*/\1/p' "$f")
    if [ -n "$a" ] && bootok "$a" "$f"; then continue; fi       # R5 F5: only a completed boot review of THIS join clears it
    RID=$(sed -n 's/^restart: //p' "$f"); SR=$(sed -n 's/^stop record: \[\(.*\)\]$/\1/p' "$f" | head -n 1)
    ACPI=$(sed -n 's/^ACPI request: //p' "$f" | head -n 1); TERM=$(sed -n 's/^VM 102 terminal: //p' "$f" | head -n 1)
    CON=$(sed -n 's/^pre-read attached and compared: [^ ]* \[\(.*\)\]$/\1/p' "$f" | head -n 1)
    [ -n "$CON" ] || CON="not recorded ($(grep -m1 -E '^(PRE-READ|no running branch|JOIN FAILED|pre-read retained)' "$f" | cut -c1-120))"
    PSB=$(sed -n 's/^pre-stop boot: //p' "$f" | head -n 1)                 # R6 F3: bootuuid=<UUID> or unknown
    HS="$HS ${a:+arm $a }restart ${RID:-UNATTRIBUTED}: stop record [${SR:-none}] => hard stop ${HSC:-unknown (no class recorded)}; ACPI request ${ACPI:-unknown}; VM 102 terminal ${TERM:-unknown}; pre-stop boot ${PSB:-unknown (not recorded)}; console before the ACPI request [$CON]; join $f;"
  done
  [ -z "$INFLIGHT" ] || HS="$HS UNJOINED controller call ($INFLIGHT): hard stop unknown;"
  if [ "$mode" = w7 ] && [ -n "$LASTJOIN" ]; then W7T=" Exit VM 102 terminal: $(sed -n 's/^VM 102 terminal: //p' "$LASTJOIN" | head -n 1)."; fi
  if [ "$mode" != w7 ]; then [ -n "$HS" ] || return 0; [ "$HS" != "$(cat "$PD/pending.last" 2>/dev/null)" ] || return 0; fi
  if [ -z "$HS" ]; then
    LINE="L126 INTx control exit handoff ($ctx): no hard-stop obligation is pending from this window (every stop record 'not submitted', or followed by a passed boot check).$W7T Restoration is recorded separately. Joins:$ALL"
  else
    LINE="L126 INTx control stop handoff ($ctx): VM 102 hard-stop obligations:$HS$W7T PENDING BOOT CHECK: the first authorized VM 102 boot after this must, before any workload, capture a bounded console witness (login window or active console session), the guest clock and the kernel disk-log witness from the guest boot epoch to the guest clock (the L117 iso-gstate boot predicate; L126 gx gstate boot + gx disklog, monitor $MON_SHA), compare the boot identity with the previous boot, inspect the raw disk lines, and STOP on a failed check; recovery credit stays pending until that receipt is linked to the join(s) above. Accountable: the coordinator (86c833ac) assigns the next VM 102 boot and verifies the receipt; the next VM 102 lock holder runs the check. Restoration is recorded separately."
  fi
  printf '%s %s\n' "$(ts)" "$LINE" >> "$SS1" && printf '%s %s\n' "$(ts)" "$LINE" >> "$SS2" || return 4
  printf '%s' "$HS" > "$PD/pending.last" || return 4
  slog "pending-boot publication ($ctx): ${LINE:0:200}"; echo "$LINE"; }
restored(){ # the restoration record (separate from the obligation); both handoffs must hold this exit attempt's
  # publication and the restoration line before the lock release
  local L f
  L="L126 INTx control restoration: VM 102 stopped (checked), 102-gpu0r absent, units/client/seat restored, the loaded 102 unit reloaded and verified, the panel client pinned back, drop-in/env/conf at their S0 values (every exit step rc 0); exit join ${LASTJOIN:-none (no restart in this window)}"
  { printf '%s %s\n' "$(ts)" "$L" >> "$SS1" && printf '%s %s\n' "$(ts)" "$L" >> "$SS2"; } || return 4
  [ -n "$XPUB" ] || return 4
  for f in "$SS1" "$SS2"; do grep -q -F "($XPUB)" "$f" && grep -q -F "INTx control restoration: " "$f" || return 4; done
  slog "restoration recorded; both STAND-STATE files hold the exit publication"; }

case $PH in
ctl)  shift; case " $CTL_OPS " in *" ${1:-} "*) ;; *) echo "ctl: [${1:-}] is not an op this sequence uses"; exit 2;; esac
      cok || { echo "ctl: a bound object does not hash to its pin"; exit 4; }
      ctlrun "$@"; exit $?;;          # R11c addendum 5 (b): one bounded re-check of the procinv mid-exit race
gx)   shift; gx "$@"; exit $?;;
own)  shift; ownstop "$@"; exit $?;;          # R4 F1: ownership cleanup as a bounded step / triage item
wsnap) wsnap "${2:?armdir}"; exit $?;;        # R7 F1: the triage snapshot inventory as a bounded step
jc)   jcollect "${2:?armdir}" "${3:?tag}"; exit $?;;   # R4 F1: the bound PID's journal as a bounded step / triage item
c1)   c1chk "${2:?armdir}" "${3:?pid}" "${4:?intid}"; exit $?;;   # R10 C1 as a bounded step
ghalt) shift; ghalt "$@"; exit $?;;                            # R11: the clean in-guest halt as a bounded step
# R11 cycle 0: the record-only re-sleep watch after wake 0 (consultation H3 discriminator): the bound endpoint's display
# state every 5 s for S s (frame --expect any, one record each) into c0-rewatch.tsv; it judges nothing (a failed read
# is recorded as such); rc 0 unless the arguments or the record are bad
rewatch) d=${2:?armdir}; s=${3:?seconds}; p=${4:?pid}; [[ $s =~ ^[0-9]+$ ]] && [ "$s" -le 120 ] && [[ $p =~ ^[0-9]+$ ]] && mkdir "$d/c0w" || exit 2
  t0=$(date +%s); i=0
  while [ $(( $(date +%s) - t0 )) -le "$s" ]; do i=$((i + 1))
    python3 -I "$MON" frame --pid "$p" --ctl "$C102" --expect any --out "$d/c0w/$i.json" > /dev/null 2>&1; r=$?
    st=$(python3 -I -c 'import json,sys; print(json.load(open(sys.argv[1])).get("state"))' "$d/c0w/$i.json" 2>/dev/null) || st=unread
    printf '%s\t%s\t%s\trc=%s\n' "$(date +%s.%N)" "$i" "$st" "$r" >> "$d/c0-rewatch.tsv" || exit 3
    sleep 5; done
  echo "REWATCH: $i reads: $(cut -f3 "$d/c0-rewatch.tsv" | sort | uniq -c | tr -s ' \n' ' ')"; exit 0;;
# R5 F2: the handoff publication and the restoration record as bounded steps (TC_PUB / XC_PUB); join context by env
pub)  LASTJOIN=${L126_LJ:-}; INFLIGHT=${L126_IF:-}; pubpend "${2:?context}" "${3:-}"; exit $?;;
rec)  LASTJOIN=${L126_LJ:-}; XPUB=${L126_XPUB:-}; restored; exit $?;;
final) [ "$DRY" = 1 ] && { echo "FINAL: python3 -I $MON final --ad $AD --pd $PD --seqstop $ISTOP --panelstop $PSTOP"; exit 0; }
       # R4 F2: read-only over the arms' records, their completion records and the latches; no stand contact
       python3 -I "$MON" final --ad "$AD" --pd "$PD" --seqstop "$ISTOP" --panelstop "$PSTOP"; exit $?;;
s0)  # read-only; writes only under $K.  VM 102 stopped.  $K/params from the coordinator's pre-window record:
     # DROPIN62_S0 ENV102_S0 CONF102_S0 RCMEM_S0 CLIENT_S0 S0_OC S0_OD GUEST_FP GUEST_HOSTKEY GUEST_BUILD
  entry work
  for k in DROPIN62_S0 ENV102_S0 CONF102_S0 RCMEM_S0 CLIENT_S0 S0_OC S0_OD GUEST_FP GUEST_HOSTKEY GUEST_BUILD; do
    [ "$DRY" = 1 ] || pv $k > /dev/null || { echo "params: $k missing"; exit 2; }; done
  # R8 (b): S0 cannot read the owner's guest settings (VM 102 is stopped): the first read is A1's boot, before workload
  echo "S0: the owner's guest settings (displaysleep 0, idleTime 0, dima's console session unlocked) are read at each arm's boot before workload (gx dset); a missing setting stops that arm"
  step 10 c "[ ! -e $PD/s0.done ] && [ ! -e $PD/claim.done ]"
  step 10 c "for t in socat flock timeout setsid sha256sum journalctl qm pvesm qemu-img python3 systemd-run ssh ssh-keyscan ssh-keygen ip ping cmp; do command -v \$t >/dev/null || { echo MISSING \$t; exit 1; }; done"
  step 10 c "sha256sum $SELF $CTLP $INVP $MON > $K/s0-bound.sha && [ \"\$(sha256sum < $CTLP | cut -c1-64)\" = $CTL_SHA ] && [ \"\$(sha256sum < $INVP | cut -c1-64)\" = $INV_SHA ] && [ \"\$(sha256sum < $MON | cut -c1-64)\" = $MON_SHA ]"
  step 10 c "[ \"\$(cat $LANED/lock.state)\" = released ] && [ ! -e $LANED/lock.owner ] && flock -n -o $FLOCKF true"
  # R4 F5: a prior VM 102 hard-stop obligation (L117's final hard stop) read from BOTH stand handoffs; they must agree.
  # Pending: A1 (the first subsequent authorized boot) discharges it with the console/clock/disk-log witnesses before workload
  step 20 c "python3 -I $MON pending --ss $SS1 --ss $SS2 --out $K/prior-pending.json"
  # finding 1: the shared watcher or any unit of this lane already present is a conflict -> read-only triage (nothing stopped)
  step 20 c "o=\$(systemctl list-units --all --plain --no-legend --no-pager 'intx-watch-102*' 'l126-*') && [ -z \"\$o\" ] && [ \"\$(sha256sum < $WATCH | cut -c1-64)\" = $WATCH_SHA ]"
  step 20 c "s=\$(qm status 102) && [ \"\$s\" = 'status: stopped' ] && [ \"\$(sha256sum < $D62 | cut -c1-64)\" = $(pv DROPIN62_S0) ] && [ ! -e $D63 ] && [ ! -e $DD/64-l117-isolation.conf ] && [ ! -e $SEATCONF ]"
  step 10 c "[ \"\$(sha256sum < $ENV102 | cut -c1-64)\" = $(pv ENV102_S0) ] && [ \"\$(sha256sum < $CONF102 | cut -c1-64)\" = $(pv CONF102_S0) ]"
  # both display expansions empty: the env file has no QDEV_DISPLAY_ (grep rc exactly 1), the unit Environment neither
  step 20 c "grep -q QDEV_DISPLAY_ $ENV102; [ \$? = 1 ] && e=\$(systemctl show -p Environment $U102) && case \"\$e\" in *QDEV_DISPLAY_*) false;; esac && [ ! -e $DD/90-l125-display-env.conf ]"
  # finding 3: VM 103 positively stopped and its gpu0r positively not running
  step 20 c "s=\$(qm status 103) && [ \"\$s\" = 'status: stopped' ] && u=\$(systemctl show -p ActiveState,MainPID,Job $U103) && [ \"\$(wc -l <<<\"\$u\")\" = 3 ] && grep -q -x -E 'ActiveState=(inactive|failed)' <<<\"\$u\" && grep -q -x 'MainPID=0' <<<\"\$u\" && grep -q -x 'Job=' <<<\"\$u\" && [ ! -e $DD104/55-uniq-vgpu-panel-failover.conf ]"
  step 120 c "$C s0-units"
  step 20 c "systemctl cat $U102 $U103 qdev-host-device@104-gpu0r v-aux-seat > $K/s0.txt && cat $ENV104 >> $K/s0.txt"
  step 120 c "$C s0-pin104 $(pv S0_OC) $(pv S0_OD)"
  step 120 c "$C s0-pin102"
  # finding 4: the stock boot tuple, every input with its own status; write-once; a failed hash, a command line without
  # a disk, or a configured qm disk (efidisk0, virtio0) without its own drive-<key> volume in the command line fails
  # R4 F4: configured disks by full path (pvesm path) against the PVE drive/blockdev node of their key, every -readconfig
  # stanza reviewed (a drive stanza is bound), every writable input inside scope C, the hook chain pinned
  step 600 c "python3 -I $MON tuple-pin --vmid 102 --vmdir $VMDIR --hook-vol $HOOK_VOL --hook-sha $HOOK_SHA --qdevctl $QDEVCTL --qdevctl-sha $QDEVCTL_SHA --vmjson $VMJSON --rc-pin $RC_TB --rc-pin $RC_MEM=$(pv RCMEM_S0) --out $K/s0-tuple.json > $K/s0-tuple.txt"
  step 10 c "python3 -I -c 'import json,sys; j=json.load(open(sys.argv[1])); print(\"serial=socket\" if j[\"serial0\"]==\"socket\" else \"serial=none\")' $K/s0-tuple.json > $K/s0-serial.txt"
  # finding 4: the guest identity (VM 102's NIC on the admitted bridge) and its host key, from the pre-window record
  step 20 c "o=\$(qm config 102) && nm=\$(sed -n 's/^net0: [a-z0-9]*=\\([0-9A-Fa-f:]*\\),bridge=\\([a-z0-9]*\\).*/\\1 \\2/p' <<<\"\$o\" | tr 'A-F' 'a-f') && read -r mac br <<<\"\$nm\" && [[ \$mac =~ ^([0-9a-f]{2}:){5}[0-9a-f]{2}\$ ]] && [ \"\$br\" = $GBR ] && (set -C; echo \"$GIP \$mac \$br\" > $GID)"
  step 20 c "[ ! -e $KH ] && [ ! -e $KP ] && [[ '$(pv GUEST_HOSTKEY)' =~ ^[A-Za-z0-9+/]+=*\$ ]] && printf '%s ssh-ed25519 %s\n' $GIP '$(pv GUEST_HOSTKEY)' > $KH.tmp && fp=\$(ssh-keygen -l -f $KH.tmp | awk '{print \$2}') && [ \"\$fp\" = '$(pv GUEST_FP)' ] && mv $KH.tmp $KH && chmod 444 $KH && (set -C; echo \"\$fp \$(sha256sum < $KH | cut -c1-64)\" > $KP)"
  step 300 c "find $FIND_ROOT -xdev \\( -path /proc -o -path /sys -o -path /tmp -o -path /var/tmp -o -path /run \\) -prune -o \\( -name '*panelctl*' -o -name 'qdev-host-select*' \\) -type f -exec sha256sum {} + > $K/client-copies.txt && awk '{print \$1}' $K/client-copies.txt | sort -u > $K/client-shas.txt"
  # every caller location that exists (none is an error: grep -r without operands would search the cwd); grep rc <= 1
  step 60 c "set --; for d in $CALLER_DIRS $CALLER_GLOB; do [ -e \"\$d\" ] && set -- \"\$@\" \"\$d\"; done; [ \$# -ge 1 ] || exit 1; grep -rl -a -e qdev-panelctl -e 'panel take' -e 'panel status' -e 'panel release' -e 'control.sock' \"\$@\" > $K/callers.txt; [ \$? -le 1 ]"
  step 120 c "$C inventory"
  step 60 c "[ ! -e $SEATCONF ] && $C seat-pin"
  step 30 c "[ \"\$(sha256sum < $PANELCTL | cut -c1-64)\" = $(pv CLIENT_S0) ] && $C pin-client $PANELCTL $(pv CLIENT_S0) pre"
  step 150 c "$C state 104"
  step 120 c "$C holders s0"
  step 300 c "$C precheck $TAR_A $SHA_A SHA256SUMS $MEM_A"
  mark s0.done "s0 recorded"
  [ "$DRY" = 1 ] || echo "S0 recorded: review $K/callers.txt, $K/s0.txt, $K/s0-tuple.json, $K/s0-bound.sha before s1";;
s1)  # claim + its deadline at once (finding 1), companion record, run dir, both packages staged (archive-verified)
  entry work
  step 10 c "[ -e $PD/s0.done ] && [ ! -e $PD/claim.done ] && [ ! -e $DL ]"
  # R4 F3: the window deadline is written BEFORE lock-take (write-once).  The controller writes and reads back its claim
  # before it appends its STAND-STATE line; when that append fails it exits 4 with the claim live: the deadline is
  # already there and `exit` recovers that positively identified claim.  claim.done follows only the read-back.
  step 10 c "(set -C; echo \$(( \$(date +%s) + $WINDOW_S )) > $DL)"
  BUDGET=reserve
  step 120 m "$C lock-take 'VM 102 L126 B-double-prime INTx control (A/B/A/B SMOKE-28 vs main 3188f8e)'"
  step 10 c "c=\$(cat $K/lock.claim) && [ -n \"\$c\" ] && [ \"\$(cat $LANED/lock.state)\" = held ] && [ \"\$(cat $LANED/lock.owner)\" = \"L126 \$c\" ] && (set -C; echo \"claim \$c deadline \$(cat $DL)\" > $PD/claim.done)"
  step 10 c "printf '%s L126: take; VM 102 claimed by the L126 stand controller (lock.state=held, lock.owner L126 %s); window %s s to %s\n' \"\$(date -u +%FT%TZ)\" \"\$(cat $K/lock.claim)\" $WINDOW_S \"\$(date -u -d @\$(cat $DL) +%FT%TZ)\" >> $UST"
  step 60 m "$C run-new"
  step 120 c "[ \"\$(sha256sum < $TAR_B | cut -c1-64)\" = $SHA_B ] && [ \"\$(sha256sum < $TAR_A | cut -c1-64)\" = $SHA_A ]"
  step 300 c "$C precheck $TAR_B $SHA_B SHA256SUMS $MEM_B"
  step 900 m "$C stage $TAR_A $SHA_A SHA256SUMS $MEM_A"      # an existing $P_A is reused only if stage_verify proves it is the tar
  step 900 m "$C stage $TAR_B $SHA_B SHA256SUMS $MEM_B"
  mark s1.done "s1 claimed and staged";;
cutover)  # seat hold, drain, both 63 files preserved, units, client, KNOWN (L117 seq cutover order)
  entry work; BUDGET=reserve
  step 10 c "[ -e $PD/s1.done ] && [ ! -e $PD/cutover.done ]"
  step 120 m "$C seat-hold"
  step 120 m "$C drain"
  step 60 c "$C mk-gpu0r-dropin $P_A && R=\$(cat $K/current-run) && cp \$R/63-l125-vm102-displays.conf $K/63-A.conf && cp \$R/dropin.diff $K/63-A.diff"
  step 60 c "$C mk-gpu0r-dropin $P_B && R=\$(cat $K/current-run) && cp \$R/63-l125-vm102-displays.conf $K/63-B.conf && cp \$R/dropin.diff $K/63-B.diff"
  step 10 c "for x in A B; do [ \"\$(grep -c '^[<>]' $K/63-\$x.diff)\" = 2 ] || exit 1; done && grep -q -F '$P_A/qdev/qdev-host ' $K/63-A.conf && grep -q -F '$P_B/qdev/qdev-host ' $K/63-B.conf && sha256sum $K/63-A.conf $K/63-B.conf $K/63-A.diff $K/63-B.diff > $K/63-files.sha"
  step 10 c "[ \"\$(sha256sum < $D62 | cut -c1-64)\" = $(pv DROPIN62_S0) ] && cp $D62 $K/62-s0.conf"   # the argv oracle
  step 120 m "$C mf-put units $K/63-A.conf $D63 644"
  step 120 m "$C mf-rm units $D62"
  step 120 m "$C mf-put client $P_A/qdev/qdev-panelctl $PANELCTL 755 replace"
  step 30 m "$C pin-client $PANELCTL $CLIENT28"
  step 60 m "$C daemon-reload"
  step 150 c "$C state 104"
  step 10 c "systemctl cat $U102 > $K/cutover-unit.txt"
  mark cutover.done "63 = A installed, 62 removed, client $CLIENT28 pinned";;
arm)  # one arm: restart, bind (finding 4), watcher + readiness, the arm monitor (finding 2), workload, collection
  case $ARG in A1|A2) PK=A; PX=$P_A; QX=$QDEV_A;; B1|B2) PK=B; PX=$P_B; QX=$QDEV_B;; *) echo "arm A1|B1|A2|B2"; exit 2;; esac
  case $ARG in B1) MATCH="--match-dir $AD/A1";; B2) MATCH="--match-dir $AD/A2 --match-dir $AD/A1";; *) MATCH="";; esac
  entry work; BUDGET=reserve; A=$AD/$ARG
  NEXT=none; for x in A1 B1 A2 B2; do [ -e "$PD/arm-$x.done" ] || { NEXT=$x; break; }; done
  NEED=$ARM_NEED_S; [ "$ARG" = A1 ] || NEED=$(( ARM_NEED_S + XC_HALT ))     # R11: the halt is part of B1/A2/B2
  step 10 c "[ -e $PD/cutover.done ] && [ $NEXT = $ARG ] && [ ! -e $PD/arm-$ARG.slot ] && [ \$(( \$(cat $DL) - \$(date +%s) - $EXIT_RESERVE_S - $TRIAGE_RESERVE_S )) -ge $NEED ] && mkdir $A $A/g"
  # R11: the previous arm's checked boot halted from inside the guest (CLEAN: VM 102 stopped and re-staged absent, the
  # restart below takes its stopped branch with no pre-read) or a recorded FALLBACK (R9's pre-read and ACPI path)
  HALTED=0
  if [ "$ARG" != A1 ]; then step "$XC_HALT" c "$SELF ghalt"
    if [ "$DRY" = 1 ]; then echo "IF <previous arm>/halt.txt is halt=CLEAN: no pre-read; VM 102 checked stopped (as A1); ELSE (FALLBACK): R9's pre-read"
    else HR=$AD/$(cat "$PD/arm-current")/halt.txt
      if grep -q '^halt=CLEAN ' "$HR"; then HALTED=1; elif ! grep -q '^halt=FALLBACK ' "$HR"; then triage "ghalt rc 0 without a CLEAN or FALLBACK record ($HR)"; fi; fi; fi
  [ "$ARG" = A1 ] || step 300 m "$C mf-put units $K/63-$PK.conf $D63 644 replace && $C daemon-reload"
  step 20 c "[ \"\$(sha256sum < $D63 | cut -c1-64)\" = \"\$(sha256sum < $K/63-$PK.conf | cut -c1-64)\" ] && [ ! -e $D62 ] && n=\$(systemctl show -p NeedDaemonReload --value $U102) && [ \"\$n\" = no ]"
  step 150 c "$C state 104"
  step 20 c "s=\$(qm status 103) && [ \"\$s\" = 'status: stopped' ] && u=\$(systemctl show -p ActiveState,MainPID,Job $U103) && [ \"\$(wc -l <<<\"\$u\")\" = 3 ] && grep -q -x -E 'ActiveState=(inactive|failed)' <<<\"\$u\" && grep -q -x 'MainPID=0' <<<\"\$u\" && grep -q -x 'Job=' <<<\"\$u\""
  # R4 F5: the guest state the restart's ACPI request and a possible hard stop meet.  A1 starts from stopped; B1/A2/B2
  # read the previous arm's running boot (it must be that arm's checked boot) BEFORE the slot; the restart's join
  # attaches this record (strict: an unattached or failed pre-read after a running-branch restart is a STOP)
  case $ARG in A1) PRE="";; B1) PRE=$AD/A1/gstate-pre.json;; A2) PRE=$AD/B1/gstate-pre.json;; B2) PRE=$AD/A2/gstate-pre.json;; esac
  [ "$HALTED" = 0 ] || PRE=""                                      # R11: halted CLEAN: stopped branch, nothing to pre-read
  if [ "$ARG" = A1 ] || [ "$HALTED" = 1 ]; then step 20 c "s=\$(qm status 102) && [ \"\$s\" = 'status: stopped' ]"
  else step 60 c "$SELF gx gstate pre"; fi
  # this arm's own unit names must not exist yet (a never-loaded transient unit shows inactive with no invocation)
  step 20 c "for u in l126-iw-102-$ARG l126-ser-102-$ARG; do o=\$(systemctl show -p ActiveState,InvocationID \$u) && [ \"\$(wc -l <<<\"\$o\")\" = 2 ] && grep -q -x 'ActiveState=inactive' <<<\"\$o\" && grep -q -x 'InvocationID=' <<<\"\$o\" || exit 1; done && [ \"\$(cat $K/panelctl.pin)\" = '$PANELCTL $CLIENT28 new' ] && (set -C; date +%s > $PD/arm-$ARG.slot) && echo $ARG > $PD/arm-current.tmp && mv $PD/arm-current.tmp $PD/arm-current"
  # R5 F4: the writable VM 102 tuple re-resolved and compared with S0's pins right before the restart is submitted
  # (configured volume resolutions, raw drives, both readconfigs, scope C, the hook inputs); a drift: no submission
  step 300 c "python3 -I $MON tuple-pin --vmid 102 --vmdir $VMDIR --hook-vol $HOOK_VOL --hook-sha $HOOK_SHA --qdevctl $QDEVCTL --qdevctl-sha $QDEVCTL_SHA --vmjson $VMJSON --rc-pin $RC_TB --rc-pin $RC_MEM=$(pv RCMEM_S0) --against $K/s0-tuple.json --out $A/tuple-presubmit.json > $A/tuple-presubmit.txt"
  # R6 F2: the controller budget is computed AT submission (after the pre-submit check): RESTART_S + 60 s (the wrapper's
  # KG teardown and the join) must fit the work budget, else the restart is refused before the call
  if [ "$DRY" = 1 ]; then RS='<min(900, avail-60) at submission, >= '$RESTART_MIN_S'>'; RSC='<RS+60>'; else RS=$(( $(avail) - 60 )); [ "$RS" -le 900 ] || RS=900
    [ "$RS" -ge "$RESTART_MIN_S" ] || triage "the restart needs ${RESTART_MIN_S} s inside the budget at submission; $RS s remain after the pre-submit check"; RSC=$(( RS + 60 )); fi
  rstep "$PRE" 1 "$RSC" "RESTART_S=$RS $C restart $QX"     # R4 F5: joined to the sole restart dir this call created
  # R5 F5: the disk-log hard-stop admission of this boot: A1 from the prior obligation read at S0 (pending = a hard
  # stop preceded this boot), B1/A2/B2 from this arm's own joined restart class (yes or possible)
  if [ "$DRY" = 1 ]; then HSB='<yes|no>'; ARMJ='<this arm join>'
  elif [ "$ARG" = A1 ]; then ARMJ=$LASTJOIN; HSB=$(python3 -I -c 'import json,sys; j=json.load(open(sys.argv[1])); print("yes" if j["ok"] is True and j["pending"] else "no")' "$K/prior-pending.json") || triage "prior-pending.json unreadable"
  else ARMJ=$LASTJOIN; case $(sed -n 's/^hard-stop: //p' "$ARMJ" | head -n 1) in yes*|possible*) HSB=yes;; *) HSB=no;; esac; fi
  # bind the live qdev-host and QEMU processes and the loaded package to this arm (finding 4: exact identities)
  if [ "$DRY" = 1 ]; then echo "BIND: arm.pin = gpu0r MainPID + start time (exe sha $QX, readlink $PX/qdev/qdev-host, plugin and libmlapi mapped from $PX) + QEMU pid (qm status --verbose) + start time"; PID='<PID>'; QPID='<QPID>'
  else
    ushow "$U102" && [ "$UA" = active ] && [ "$UP" -gt 1 ] || triage "102-gpu0r is not active with a MainPID after the restart"
    PID=$UP; PSTART=$(pidstart "$PID") && [ -n "$PSTART" ] || triage "no start time for $PID"
    [ "$(sha "/proc/$PID/exe")" = "$QX" ] && [ "$(readlink "/proc/$PID/exe")" = "$PX/qdev/qdev-host" ] || triage "pid $PID is not this arm's qdev-host"
    grep -q -F "$PX/qdev/plugins/uniq-vgpu.so" "/proc/$PID/maps" && grep -q -F "$PX/lib/libmlapi.so" "/proc/$PID/maps" || triage "pid $PID does not map this arm's plugin and libmlapi"
    o=$(timeout 10 qm status 102 --verbose) || triage "qm status 102 --verbose failed"
    QPID=$(sed -n 's/^pid: //p' <<<"$o"); [[ $QPID =~ ^[0-9]+$ ]] && QSTART=$(pidstart "$QPID") && [ -n "$QSTART" ] || triage "no running QEMU for VM 102 ($QPID)"
    (set -C; echo "$PID $PSTART $(date +%s) $QPID $QSTART" > "$A/arm.pin") || triage "arm.pin write"; slog "bound: gpu0r $PID/$PSTART QEMU $QPID/$QSTART"
  fi
  step 30 c "python3 -I $MON argv --dropin $K/62-s0.conf --pkg $PX --pid $PID > $A/argv.txt"
  step 300 c "python3 -I $MON tuple-check --pin $K/s0-tuple.json --qpid $QPID --vmjson $VMJSON --out $A/tuple.json > $A/tuple.txt"
  # the owned, per-arm watcher and (S0 serial socket only) serial capture; each launch's invocation recorded (finding 1)
  step 30 c "systemd-run --unit=l126-iw-102-$ARG --collect --quiet -p Nice=10 -p CPUQuota=10% -p RuntimeMaxSec=3000 $WATCH --vmid 102 --out $A/intx-watch --marker $A/INTX-WATCH.marker"
  ownrec watch "l126-iw-102-$ARG"
  if [ "$DRY" = 1 ] || [ "$(cat "$K/s0-serial.txt" 2>/dev/null)" = serial=socket ]; then
    step 30 c "grep -q -x serial=socket $K/s0-serial.txt && systemd-run --unit=l126-ser-102-$ARG --collect --quiet -p RuntimeMaxSec=3000 socat -u UNIX-CONNECT:$QSERIAL OPEN:$A/serial.log,creat,append"
    ownrec serial "l126-ser-102-$ARG"
  fi
  # readiness (finding 2): one start record with this QEMU PID, this qdev-host PID and the INTID, then an E=1 heartbeat
  step "$(( READY_S + 10 ))" c "python3 -I $MON ready --watchlog $A/intx-watch/watch.log --qpid $QPID --pid $PID --intid $INTID_EXP --timeout $READY_S --out $A/ready.json"
  if [ "$DRY" = 1 ]; then echo "MONITOR START: $MON arm --armdir $A --arm $ARG --pid <PID> --pstart <PSTART> --qpid <QPID> --seq $SELF --watchunit/--watchinv (own-watch) [--serialunit/--serialinv] --ctl $C102 --panelstop $PSTOP --seqstop $ISTOP $MATCH $MON_X; wait for mon.ready (first poll)"
  else
    read -r wu wi _ < "$A/own-watch" || triage "no watcher ownership record"; SER=()
    [ -f "$A/own-serial" ] && { read -r su si _ < "$A/own-serial" || triage "own-serial unreadable"; SER=(--serialunit "$su" --serialinv "$si"); }
    cok || triage "a bound object changed (before the monitor start)"
    # R5 F1: the monitor leads its own session (its journal follower stays in it): monreap reaps it by session id
    setsid python3 -I "$MON" arm --armdir "$A" --arm "$ARG" --pid "$PID" --pstart "$PSTART" --qpid "$QPID" --seq "$SELF" \
      --watchunit "$wu" --watchinv "$wi" "${SER[@]}" --ctl "$C102" --panelstop "$PSTOP" --seqstop "$ISTOP" $MATCH $MON_X \
      > "$A/mon.out" 2>&1 < /dev/null &
    MPID=$!; MSTART=$(pidstart "$MPID") || true; [ -n "$MSTART" ] || triage "the arm monitor did not start"
    echo "$MPID $MSTART" > "$A/mon.pid"; MONF=$A/MON.STOP
    for _ in $(seq 60); do [ -e "$A/mon.ready" ] && break; monchk "monitor start"; sleep 0.5; done
    [ -e "$A/mon.ready" ] || triage "the arm monitor did not complete its first poll within 30 s"; slog "monitor $MPID live"
  fi
  # C1 for this process (R10): its INTx init and raise lines in its own journal since the restart slot, and its ready record
  step 70 c "$SELF jc $A boot"                                 # R4 F1: a bounded, cancellable step (was a direct call)
  step 20 c "$SELF c1 $A $PID $INTID_EXP"
  waitc "$SETTLE_S"
  # finding 4: the actual guest session, before any workload: the presented key, identity, stock driver, IRQ nubs, tools
  step 30 c "$SELF gx keyseen"
  step 60 c "$SELF gx id"
  # R5 F6: the boot-wide timeout query (tboot) runs AFTER the settle and BEFORE workload: it covers the guest boot
  # epoch .. its own guest clock, so the settle interval is covered by this boot-wide query (not by a live probe; R5
  # has none); then the boot check (console witness + Finder session, fresh boot, guest clock, boot-scoped disk log)
  step 150 c "$SELF gx tboot \$(cat $A/guest-boot-epoch)"
  step 60 c "$SELF gx gstate boot"
  step 150 c "$SELF gx disklog \$(cat $A/guest-boot-epoch) \$(python3 -I -c 'import json,sys; print(json.load(open(sys.argv[1]))[\"guest_now\"])' $A/gstate-boot.json) $HSB"
  # R5 F5: the ONE-line boot-check terminal, bound to the authenticated boot, this arm's complete join (its RID-bound
  # terminal, call epoch <= boot) and the hard-stop admission; A1's also names the prior obligation's RIDs and boots
  # R6 F4: the console witness, the disk-log window (boot epoch .. that witness's guest clock) and the boot-wide C4 read
  # bound to the authenticated boot (guest-id.json); A1's boot must differ from every inherited pre-stop boot
  step 20 c "python3 -I $MON bootpass --arm $ARG --id $A/guest-id.json --gstate $A/gstate-boot.json --disk $A/disklog.json --c4 $A/c4-boot.json --join $ARMJ --hardstop $HSB --prior $K/prior-pending.json --out $A/boot-pass.txt"
  # A1 is the first authorized boot after a pending prior hard stop: its receipt carries that terminal line verbatim
  if [ "$ARG" = A1 ] && { [ "$DRY" = 1 ] || [ "$HSB" = yes ]; }; then
    # R6 F3: the exact receipt line is written once to a1-receipt.txt, appended to both handoffs and read back whole
    # (grep -x) from both; only that read-back discharges the inherited obligation (a1disch); on a failure the
    # obligation stays in every later publication and the guarded exit stays available
    if [ "$DRY" = 1 ]; then echo "A1 RECEIPT: write once $A/a1-receipt.txt = [<UTC> L126 A1 boot-check receipt for the prior VM 102 hard stop(s), before any workload: <boot-pass.txt> (prior clearing on record: $PRIOR_CLEARED; raw disk lines $A/g/disklog.body)]"
    else bootok A1 "$ARMJ" || triage "A1's boot-check terminal does not verify against its join and records"
      (set -C; printf '%s L126 A1 boot-check receipt for the prior VM 102 hard stop(s), before any workload: %s (prior clearing on record: %s; raw disk lines %s)\n' \
        "$(ts)" "$(cat "$A/boot-pass.txt")" "$PRIOR_CLEARED" "$A/g/disklog.body" > "$A/a1-receipt.txt") || triage "the A1 receipt record cannot be written"; fi
    step 20 c "cat $A/a1-receipt.txt >> $SS1 && cat $A/a1-receipt.txt >> $SS2 && grep -q -x -F -f $A/a1-receipt.txt $SS1 && grep -q -x -F -f $A/a1-receipt.txt $SS2"
    [ "$DRY" = 1 ] && echo "A1 DISCHARGE: bootok A1 + the exact a1-receipt.txt line read back from $SS1 and $SS2 (a1disch), else STOP" \
      || a1disch || triage "A1's receipt is not read back from both handoffs: the inherited obligation stays pending"; fi
  # R8 (b): the owner's settings on this boot, before any workload (after the boot check and A1's receipt, which do not
  # depend on them): displaysleep 0 in every pmset -g line, -currentHost idleTime 0, GUSER's console session unlocked;
  # anything else (or an unread value) is a STOP
  step 40 c "$SELF gx dset"
  step 90 c "$SELF gx drv"
  step 90 c "$SELF gx irqgfx"
  step 90 c "$SELF gx irqmap"
  step 90 c "$SELF gx tools"
  step 150 c "$SELF gx pred \$(cat $A/guest-boot-epoch)"     # R11 (H5): the positive control, IOSurfaceRoot's kernel line (PRED_LINE)
  # R11 P0 / cycle 0 (coordinator decision on consultation H3/H6): one forced display sleep and recorded wake before the
  # measured cycles, in every arm (A1's is P0, the window's first boot): the endpoint ON, gx sleep 0, the endpoint OFF and
  # the journal asleep edge, gx wake 0 (caffeinate -u -t 5), the endpoint ON and the awake edge - a failure is a STOP
  # before any measured phase - then a 90 s record-only re-sleep watch (c0-rewatch.tsv); no phase marks, nothing scored
  step 20 c "python3 -I $MON frame --pid $PID --ctl $C102 --expect on --out $A/c0-pre-frame.json"
  TS=$(tnow "SLEEP0"); step 40 c "$SELF gx sleep 0"
  waitc "$SLEEP_WAIT_S"
  step 30 c "python3 -I $MON frame --pid $PID --ctl $C102 --expect off --out $A/sleep0-frame.json && python3 -I $MON dedge --armdir $A --state off --since $TS --out $A/sleep0-edge.json"
  waitc "$C0_GAP_S"
  TW=$(tnow "WAKE0"); step 40 c "$SELF gx wake 0"
  waitc "$WAKE_WAIT_S"
  step 30 c "python3 -I $MON frame --pid $PID --ctl $C102 --expect on --out $A/wake0-frame.json && python3 -I $MON dedge --armdir $A --state on --since $TW --out $A/wake0-edge.json"
  step "$(( C0_WATCH_S + 40 ))" c "$SELF rewatch $A $C0_WATCH_S $PID"
  # R11 REWORK 020817Z F2: cycle 0's display/journal evidence holds for the same QEMU/qdev-host after a guest reboot, so
  # its end re-authenticates the guest boot before any measured action or mark: the bounded authenticated round trip
  # (gx rt 0: kern.bootsessionuuid = gx id's authenticated boot, RT_MAX_MS), as at each measured wake; else STOP
  step 20 c "$SELF gx rt 0 > $A/c0-rt.txt"
  for c in 1 2; do
    # R8 (b): the burst runs on a displayed desktop (owner settings: no idle display sleep, no lock): the bound endpoint
    # ON before the phase begins, else STOP.  R11 (H3): a recorded user-activity wake first (gx uwake), unconditionally
    step 40 c "$SELF gx uwake ${c}b"
    step 20 c "python3 -I $MON frame --pid $PID --ctl $C102 --expect on --out $A/burst$c-pre-frame.json"
    pmark begin "burst$c"; [ "$DRY" = 1 ] || T0B=$(date +%s)
    step $(( BURST_S + 40 )) c "$SELF gx burst $c"           # its successful terminal (BURST_DONE n>=1, rc 0) is required
    [ "$DRY" = 1 ] && waitc "max(0, $PH_BURST - elapsed)" || { r=$(( PH_BURST - ($(date +%s) - T0B) )); [ $r -le 0 ] || waitc $r; }
    pmark end "burst$c"
    phase "idle$c" "$PH_IDLE"
    # R7 (W): the bound endpoint's display state ON (frame --expect on) precedes the capture; a display off is a STOP.
    # R8 (b): R7's recorded wake before it (gx dwake) is gone.  R11 (H3): a recorded user-activity wake (gx uwake) is back
    # before this read, unconditionally: after wake 1 the display may have re-slept (L117 R5m A1: ~30 s)
    step 40 c "$SELF gx uwake ${c}s"
    step 20 c "python3 -I $MON frame --pid $PID --ctl $C102 --expect on --out $A/pre-sleep$c-frame.json"
    step 200 c "t=\$(date +%s) && $C shot $ARG-pre-sleep$c && python3 -I $MON pngok --file $K/run-$ARG-pre-sleep$c-half.png --since \$t"
    TS=$(tnow "SLEEP$c"); step 40 c "$SELF gx sleep $c"
    waitc "$SLEEP_WAIT_S"
    # R8 (a): sleep evidence = the bound endpoint OFF and the journal asleep edge after the sleep call.  On this stack
    # a slept display disables the scanout (uniq-vgpu.c pvg_display_sleep), so a fresh capture here means the display
    # did not sleep: STOP with rc 9 (the latched STOP line names it).  (Replaces R6 finding 6's "a fresh valid
    # capture" branch.)  An edge between TS and the call itself can only be the display's own sleep: the state is OFF
    # either way, which is what the sleep phase needs.
    step 230 c "t=\$(date +%s); if $C shot $ARG-sleep$c && python3 -I $MON pngok --file $K/run-$ARG-sleep$c-half.png --since \$t; then echo 'a fresh capture during the sleep: the display did not sleep' >&2; exit 9; fi; python3 -I $MON frame --pid $PID --ctl $C102 --expect off --out $A/sleep$c-frame.json && python3 -I $MON dedge --armdir $A --state off --since $TS --out $A/sleep$c-edge.json"
    phase "sleep$c" "$PH_SLEEP"
    TW=$(tnow "WAKE$c"); step 40 c "$SELF gx wake $c"
    # R4 F6: gx rt gates the authenticated ssh round trip itself (<= RT_MAX_MS) and prints ssh_rt_ms; the fence and
    # parse around it are recorded separately
    step 20 c "s=\$(date +%s%N) && $SELF gx rt $c > $A/wake$c-rt.txt && echo \"fence_and_step_ms=\$(( (\$(date +%s%N) - s) / 1000000 ))\" >> $A/wake$c-rt.txt"
    waitc "$WAKE_WAIT_S"
    # R7 (W): the display state ON before the wake capture (the wake above is the recorded caffeinate -u wake)
    step 20 c "python3 -I $MON frame --pid $PID --ctl $C102 --expect on --out $A/wake$c-pre-frame.json"
    # R8 (a): the wake gate = the endpoint ON (above), a fresh valid capture and the journal awake edge after the wake
    # call; no image comparison (the woken display shows the lock screen, whose wallpaper animates: L117 R5m A1)
    step 230 c "t=\$(date +%s) && $C shot $ARG-wake$c && python3 -I $MON pngok --file $K/run-$ARG-wake$c-half.png --since \$t && python3 -I $MON dedge --armdir $A --state on --since $TW --out $A/wake$c-edge.json"
    step 90 c "$SELF gx wsrep \$(cat $A/guest-boot-epoch) $c && echo ok > $A/wake$c.ok"
    phase "postwake$c" "$PH_POST"
  done
  # collection, with the monitor still live (finding 2).  R4 F5: the graphics error/fault classes first (kept distinct
  # from C4), then the final boot-wide timeout query: its guest clock (GNOW) is the credited C4 cutoff (after the
  # boot epoch and after tboot's cutoff); MON.END follows at once, and the monitor makes a final host + serial
  # observation and the closed-phase scoring before it acknowledges
  step 180 c "$SELF gx errlog \$(cat $A/guest-boot-epoch)"
  step 150 c "$SELF gx tfinal \$(cat $A/guest-boot-epoch)"
  if [ "$DRY" = 1 ]; then echo "MONITOR END: touch $A/MON.END; wait <= 90 s (final host/serial poll, closed-phase scoring); rc 0 and no MON.STOP required; its session reaped (no member left)"
  else : > "$A/MON.END"; for _ in $(seq 180); do malive || break; budgetchk; sleep 0.5; done
    malive && triage "the arm monitor did not acknowledge MON.END within 90 s"
    wait "$MPID"; r=$?
    monreap || triage "the arm monitor's session kept a member after MON.END (recorded survivor)"   # R5 F1
    [ -s "$A/MON.STOP" ] && triage "monitor STOP: $(head -1 "$A/MON.STOP")"; [ $r = 0 ] || triage "the arm monitor ended with rc $r"
  fi
  step 70 c "$SELF jc $A end"                                  # R4 F1: bounded step
  # R6 F1: ownership cleanup quiesces the watcher first (SIGSTOP; DISARMED, or FIRED and drained for TRIGGERED within
  # WD s, charged to the work budget with the cleanup's own cap); a fired watcher is then a STOP by the check below
  if [ "$DRY" = 1 ]; then echo "WD = min($TC_SNAP, avail - $TC_OWN - $KG): the watcher drain bound (work budget)"; step "$TC_OWN+<WD>" c "L126_WDRAIN=<WD> $SELF own $A/own-*"
  else WD=$(( $(avail) - TC_OWN - KG )); [ "$WD" -le "$TC_SNAP" ] || WD=$TC_SNAP; [ "$WD" -ge 0 ] || WD=0
    step "$(( TC_OWN + WD ))" c "L126_WDRAIN=$WD $SELF own $A/own-*"; fi   # R4 F1: bounded step; recorded invocations only
  # R7 F1: the arm gate reads the checked cleanup disposition: credit only for DISARMED with no trigger artifact of any
  # kind (a logged TRIGGER line included); anything else is a STOP whose record carries the disposition line
  if [ "$DRY" = 1 ]; then echo "WATCHER GATE: $A/watch-stop.txt last line DISPOSITION=DISARMED and no TRIGGER line in watch.log, no trigger.txt, no TRIGGERED, no marker; else STOP (the record carries the disposition)"
  else WG=$(wgate "$A") || triage "no arm credit: $WG"; slog "watcher gate: DISARMED ($A/watch-stop.txt)"; fi
  step 150 c "$C state 104"
  # R4 F2: the acceptance record only after the watcher, trigger and 104 checks; rc 4 on a confirmed C2a violation
  step 60 c "python3 -I $MON score --armdir $A --arm $ARG $MATCH --seqstop $ISTOP > $A/score.txt"
  mark "arm-$ARG.done" "arm $ARG collected";;
exit)  # the clear-controller exit: after a full run, a partial s1/cutover, a partial claim or an L126.STOP
  # R4 F3: ONE deadline.  Every exit step runs with the caps of the exit steps after it kept (XREM, from the plan below;
  # a skipped step still releases its cap).  A refusal or a STOP keeps the claim and writes what remains
  # ($PD/exit-remaining-*.txt).  PANEL.STOP (the controller latch) and a 104 drift keep the claim for the coordinator.
  entry exit; BUDGET=window; XATT=$(date -u +%Y%m%dT%H%M%SZ)-$$; [ "$DRY" = 1 ] && XATT='<attempt>'
  if [ "$DRY" = 1 ]; then echo "EXIT CHECKS: exit.done absent; claim.done + the L126 claim live, OR the deadline written + the L126 claim live (a partial lock-take: recovered); bound objects intact; an L126.STOP only recorded"
    echo "EXIT PLAN (cap s, XREM = the caps after the current step): $XPLAN"
  else
    [ ! -e "$PD/exit.done" ] || { echo "REFUSE exit: done already"; exit 3; }
    # R5 F2: a release that already took effect (an earlier attempt's release record, lock.state released, no L126
    # owner, no recorded survivor): nothing is stopped or released again; only the lane's own records remain
    if compgen -G "$PD/release-*.txt" > /dev/null && [ "$(cat "$LANED/lock.state" 2>/dev/null)" = released ] \
       && [ ! -e "$LANED/lock.owner" ] && [ ! -e "$K/lock.claim" ] && ! survalive; then
      h=$(grep -c -F 'L126: L126 VM 102 INTx control done' "$SS1" 2>/dev/null)
      slog "exit: post-release retry: the claim is RELEASED (lock.state released; the controller's handoff line in $SS1: ${h:-0}); records only"
      xat ust; step "$XC_REC" c "printf '%s L126: done (post-release retry %s); claim RELEASED by an earlier attempt (lock.state released, controller handoff line count %s); VM 102 state as recorded by that attempt.\n' \"\$(date -u +%FT%TZ)\" $XATT ${h:-0} >> $UST"
      xat mark; mark exit.done "exit: post-release records completed"; exit 0; fi
    if [ -e "$PD/claim.done" ]; then claimok || { xremaining "the L126 claim is not live (lock.state/lock.owner)"; echo "REFUSE exit: the L126 claim is not live"; exit 3; }
    elif [ -e "$DL" ] && claimok; then
      (set -C; { echo "partial claim recovered by exit $XATT at $(ts): claim [$(cat "$K/lock.claim")] live (lock.state held, lock.owner L126 <claim>), deadline $(cat "$DL"), claim.done absent (lock-take's STAND-STATE append or the read-back did not complete)"; } > "$PD/claim-partial-$XATT.txt") \
        || { echo "REFUSE exit: the partial-claim record cannot be written"; exit 3; }
      slog "exit: partial claim recovered ($PD/claim-partial-$XATT.txt)"
    # R6 F2: every refusal writes the deadline-aware record once (xremaining: facts and mf-show only inside the deadline)
    elif [ -e "$DL" ]; then xremaining "the deadline was written but no live L126 claim exists"; echo "REFUSE exit: the deadline was written but no live L126 claim exists (lock-take did not claim; nothing to release; record in $PD/exit-remaining-*)"; exit 3
    else echo "REFUSE exit: no claim was taken (nothing to release)"; exit 3; fi
    cok || { xremaining "a bound object changed"; echo "REFUSE exit: a bound object changed: the coordinator decides"; exit 3; }
    [ -e "$ISTOP" ] && slog "exit after $ISTOP: $(head -1 "$ISTOP")"
    [ "$(left)" -ge "$XSUM" ] || slog "exit: $(left) s remain to the deadline, the exit plan needs $XSUM s (steps that do not fit stop with a remaining record)"
  fi
  xat own;   step "$XC_OWN" c "$SELF own $AD/*/own-*"
  xat show;  step "$XC_SHOW" c "$C stop-show"
  xat s104a; step "$XC_STATE" c "$C state 104"
  # 102: a guarded stop only if this run ever restarted it (an arm slot); untouched, the stopped terminal is checked directly
  # a retry after an earlier exit attempt whose guarded stop is joined and confirmed (the seat hold may already be
  # rolled back, which the controller's restart requires): VM 102 is checked stopped and that join stands
  PJ=""; [ "$DRY" = 1 ] || PJ=$(grep -l '^VM 102 terminal: confirmed' "$PD"/join-exit-*.txt 2>/dev/null | tail -n 1)
  if [ -n "$PJ" ] && [ "$(timeout 10 qm status 102 2>/dev/null)" = 'status: stopped' ]; then
    slog "exit: VM 102 is stopped and an earlier attempt's guarded stop is joined and confirmed ($PJ): no second stop"
    xat pub; LASTJOIN=$PJ; XPUB="exit attempt $XATT (the guarded stop joined in $PJ stands; VM 102 stopped, checked)"
    pubstep "$XPUB" w7 avail "$XC_PUB" || triage "the exit handoff could not be written into both STAND-STATE files (rc $RRC)"
  elif [ "$DRY" = 1 ] || compgen -G "$PD/arm-*.slot" > /dev/null; then
    # R11: the current arm's boot halted from inside the guest first (exit mode: CLEAN, or a recorded FALLBACK with rc 0;
    # a STOP only when VM 102 stopped but is not re-stageable); after CLEAN the pre-read below finds VM 102 stopped and
    # the guarded stop takes its stopped branch (no ACPI request, no hard stop, no obligation)
    xat halt
    if [ "$DRY" = 1 ]; then echo "[cap ${XC_HALT}s c] $SELF ghalt exit <attempt> (only with a current arm and VM 102 running)"
    else x=$(cat "$PD/arm-current" 2>/dev/null)
      if [[ $x =~ ^(A1|B1|A2|B2)$ ]] && [ "$(timeout 10 qm status 102 2>/dev/null)" = 'status: running' ]; then step "$XC_HALT" c "$SELF ghalt exit $XATT"
      else slog "exit halt: no current arm or VM 102 not running"; fi; fi
    # the exit pre-read (R4 F5): the running boot the ACPI request meets; best effort, recorded either way (strict 0:
    # an unavailable pre-read stays an explicit no-credit record in the join and the handoff)
    xat pre
    if [ "$DRY" = 1 ]; then echo "[cap ${XC_PRE}s c] $SELF gx gstate exit-<attempt> (best effort; else an UNAVAILABLE record)"; XPRE='$AD/<current arm>/gstate-exit-<attempt>.json'
    else x=$(cat "$PD/arm-current" 2>/dev/null); XPRE=$AD/$x/gstate-exit-$XATT.json
      if [[ $x =~ ^(A1|B1|A2|B2)$ ]] && [ "$(timeout 10 qm status 102 2>/dev/null)" = 'status: running' ]; then
        runstep "$XC_PRE" c "$SELF gx gstate exit-$XATT"; [ "$RRC" = 0 ] || slog "exit pre-read rc $RRC${RWHY:+ ($RWHY)}"
      else slog "exit pre-read: no current arm or VM 102 not running"; fi
      [ -s "$XPRE" ] || { mkdir -p "$(dirname "$XPRE")" && printf '{"ok": false, "observation": "UNAVAILABLE", "why": "the exit pre-read produced no record (arm [%s]; rc %s)", "at": "%s"}\n' "$x" "${RRC:-none}" "$(ts)" > "$XPRE"; } \
        || triage "exit: the pre-read record cannot be written"; fi
    xat restart
    if [ "$DRY" = 1 ]; then RS='<min('$EXIT_RESTART_S', left - XREM - '$XC_KILL'), >= '$EXIT_RESTART_MIN_S'>'; RSC=$(( EXIT_RESTART_S + XC_KILL ))
    else RS=$(( $(left) - XREM - XC_KILL )); [ "$RS" -le "$EXIT_RESTART_S" ] || RS=$EXIT_RESTART_S
      [ "$RS" -ge "$EXIT_RESTART_MIN_S" ] || triage "exit: the guarded stop needs ${EXIT_RESTART_MIN_S} s; $RS remain after the later exit steps' caps"; RSC=$(( RS + XC_KILL )); fi
    rstep "$XPRE" 0 "$RSC" "RESTART_S=$RS $C restart stopped"      # joined; publishes the hard-stop obligation (both files)
  else
    xat pub; XPUB="exit attempt $XATT (no VM 102 restart in this window)"
    [ "$DRY" = 1 ] && echo "EXIT PUBLISH the exit handoff (pending or none) into $SS1 and $SS2 [cap ${XC_PUB}s m, inside avail]" || pubstep "$XPUB" w7 avail "$XC_PUB" || triage "the exit handoff could not be written into both STAND-STATE files (rc $RRC)"
  fi
  xat term;  step "$XC_TERM" c "s=\$(qm status 102) && [ \"\$s\" = 'status: stopped' ] && u=\$(systemctl show -p ActiveState,MainPID,Job $U102) && grep -q -x -E 'ActiveState=(inactive|failed)' <<<\"\$u\" && grep -q -x 'MainPID=0' <<<\"\$u\" && grep -q -x 'Job=' <<<\"\$u\""
  # an absence needs a proven capture: the helper's BOOT and END rc=0 lines, then neither a QDEV control= nor a SOCK path=
  xat inv;   step "$XC_INV" c "$C inventory > $K/exit-inventory.txt && grep -q '^BOOT ' $K/exit-inventory.txt && grep -q -x 'END rc=0' $K/exit-inventory.txt && { grep -q -E '(control=|SOCK path=)$C102( |\$)' $K/exit-inventory.txt; [ \$? = 1 ]; }"
  # only the manifest groups this run applied (the controller's own record), newest first inside each group.  R4 F3:
  # whenever the units group has ANY entry (open or already rolled back by an earlier attempt), the daemon is reloaded
  # and the LOADED 102 unit is verified (NeedDaemonReload=no, 62 among its drop-ins, 63 not) before the release
  if [ "$DRY" = 1 ] || [ -s "$K/current-run" ]; then
    xat mf;  step "$XC_MF" c "$C mf-show > $K/exit-mf-$XATT.txt"
    for g in units client seat; do xat "rb-$g"
      if [ "$DRY" = 1 ]; then echo "IF open $g entries in $K/exit-mf-$XATT.txt:"; else
        o=$(sed -n "s/^open $g: //p" "$K/exit-mf-$XATT.txt"); [ "$(grep -c "^open $g: " "$K/exit-mf-$XATT.txt")" = 1 ] || triage "mf-show has no single 'open $g' line"
        [ -n "${o// /}" ] || { slog "exit: group $g has no open entries"; continue; }; fi
      step "$XC_RB" m "$C mf-rollback $g"
    done
    if [ "$DRY" = 1 ] || awk -F'\t' '$2 == "units" { n++ } END { exit n ? 0 : 1 }' "$K/exit-mf-$XATT.txt"; then
      xat reload; step "$XC_RELOAD" m "$C daemon-reload"
      xat unit;   step "$XC_UNIT" c "o=\$(systemctl show -p NeedDaemonReload,DropInPaths $U102) && grep -q -x 'NeedDaemonReload=no' <<<\"\$o\" && d=\" \$(sed -n 's/^DropInPaths=//p' <<<\"\$o\") \" && case \$d in *' $D62 '*) ;; *) exit 1;; esac && case \$d in *' $D63 '*) exit 1;; esac && echo \"\$o\" > $K/exit-unit-$XATT.txt"
    else slog "exit: the units group has no manifest entry (no reload needed)"; fi
  fi
  xat pin
  if [ "$DRY" = 1 ] || [ "$(cat "$K/panelctl.pin" 2>/dev/null)" != "$PANELCTL $(pv CLIENT_S0) pre" ]; then
    step "$XC_PIN" m "$C pin-client $PANELCTL $(pv CLIENT_S0) pre"; fi
  xat s104b; step "$XC_STATE" c "$C state 104"
  xat check; step "$XC_CHECK" c "[ \"\$(sha256sum < $D62 | cut -c1-64)\" = $(pv DROPIN62_S0) ] && [ ! -e $D63 ] && s=\$(qm status 102) && [ \"\$s\" = 'status: stopped' ] && [ ! -e $SEATCONF ] && [ \"\$(sha256sum < $PANELCTL | cut -c1-64)\" = $(pv CLIENT_S0) ] && [ \"\$(sha256sum < $CONF102 | cut -c1-64)\" = $(pv CONF102_S0) ]"
  xat restored; [ "$DRY" = 1 ] && echo "RESTORED [cap ${XC_PUB}s m]: the restoration line into $SS1 and $SS2; both must hold this exit's publication" || { recstep || triage "the restoration record could not be written into both STAND-STATE files (rc $RRC)"; }
  # R5 F2: the release attempt is recorded first; the controller publishes lock.state=released BEFORE its handoff
  # append, so a failed release call or a failed later record is classified by the observed claim state (triage and
  # xremaining print KEPT / RELEASED), and a retry after a release that took effect does only the records (below)
  xat release; [ "$DRY" = 1 ] || ! survalive || triage "a recorded survivor ($K/survivors-*.txt) is still alive: the claim stays held (recovery custody)"
  [ "$DRY" = 1 ] || { (set -C; echo "release attempt $XATT at $(ts): claim [$(cat "$K/lock.claim" 2>/dev/null)]" > "$PD/release-$XATT.txt") || triage "the release-attempt record cannot be written"; }
  step "$XC_REL" m "$C lock-release 'L126 VM 102 INTx control done; VM 102 stopped, 62 restored, seat and client restored.'"
  xat ust;   step "$XC_REC" c "printf '%s L126: done; VM 102 stopped, handed-over state verified, claim released (flock free).\n' \"\$(date -u +%FT%TZ)\" >> $UST"
  xat mark;  mark exit.done "exit: handed over";;
*) echo "usage: l126-seq.sh s0|s1|cutover|arm A1|B1|A2|B2|exit|final | ctl OP... | gx NAME [ARG...]"; exit 2;;
esac
