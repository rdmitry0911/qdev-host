/* PANEL-HANDOVER-01: one physical panel (a --kms connector) shared by several qdev-host instances.
 *
 * The holder of the panel (the instance that holds DRM master on the --kms card) records itself in the display-owner
 * file, one line "<id>" or "none", written atomically (a temporary file in the same directory, then rename) when it
 * takes the panel, when it releases it and when it exits cleanly.  Other host services (v-aux-seat) read that file;
 * qdev-panelctl moves the panel with the control-socket verbs "panel release" / "panel take" / "panel status".
 *
 * The id is the Proxmox VMID of the instance's VM.  An instance finds the control socket of another id from a
 * template: every "%v" becomes the id, "%%" a "%", and the result is a glob(3) pattern; of the sockets it matches, the
 * one that answers "panel status" with "owner" or "standby" is that id's panel instance.  The default follows the
 * qdev-host unit convention (pve/qdev_pve.py unit_run_dir/device_control): /run/qdev-host/<vmid>-<devid>/control.sock.
 *
 * Overrides (environment): QDEV_PANEL_OWNER_FILE (the display-owner path), QDEV_PANEL_SOCKETS (the template).
 * This module has no GLib dependency (qdev-panelctl links it alone).
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PANEL_OWNER_H
#define PANEL_OWNER_H
#include <stdbool.h>
#include <stddef.h>

#define PANEL_OWNER_FILE_DEFAULT "/run/qdev-host/display-owner"
#define PANEL_SOCKETS_DEFAULT    "/run/qdev-host/%v-*/control.sock"
#define PANEL_ID_MAX             32    /* an id is 1..31 characters of [0-9A-Za-z_.-], and never "none" */
#define PANEL_REPLY_MAX          256

/* the environment's override, else the default */
const char *panel_owner_file(void);
const char *panel_sockets_template(void);

bool panel_id_valid(const char *id);

/* The display-owner file: 0 with id[0] = 0 for "none" or a missing file, 0 with the id, -EINVAL for content that is not
 * one valid id or "none" (an optional final newline), else -errno of the read. */
int panel_owner_read(const char *file, char *id, size_t n);
/* Atomic replacement: id (NULL or "" writes "none") into "<dir>/.<name>.<pid>.tmp", mode 0644, then rename over file.
 * 0 or -errno (the temporary file is removed on failure).
 * R2: every writer serializes on flock(LOCK_EX) of the sidecar "<file>.lock" (created 0644), so a clear_if's
 * read-compare-write is one step against any publication; readers (v-aux, panel_owner_read) take no lock.  With an id,
 * the sidecar "<file>.pid" ("<id> <pid>\n", the writer's pid; replaced atomically before the record) tells a live
 * holder that does not answer yet from a stale record (panel_owner_alive); "none" removes it.  The record's own format
 * is unchanged: one line "<vmid>" or "none".
 * R3: the lock is taken with LOCK_NB, polled until a bound (PANEL_OWNER_LOCK_MS, or lock_ms of the _within forms):
 * then -ETIMEDOUT and the record is left alone - no writer waits for it without a bound. */
#define PANEL_OWNER_LOCK_MS 1000
int panel_owner_write(const char *file, const char *id);
int panel_owner_write_within(const char *file, const char *id, int lock_ms);
/* Write "none" only while the file names id (a release or exit must not erase a newer owner): 0 written, 1 the file
 * names another owner or none (left alone), -errno.  Under the lock above. */
int panel_owner_clear_if(const char *file, const char *id);
int panel_owner_clear_if_within(const char *file, const char *id, int lock_ms);
/* True when "<file>.pid" names id and that process exists (kill 0: 0 or EPERM).  False: no sidecar, another id, or
 * the process is gone (the record is stale). */
bool panel_owner_alive(const char *file, const char *id);

/* One command line to a qdev-host control socket and its one reply line (without the newline), bounded by timeout_ms
 * for the whole exchange.  0; -ENOENT / -ECONNREFUSED: no instance listens there (gone); -ETIMEDOUT; else -errno. */
int panel_request(const char *socket_path, const char *line, char *reply, size_t n, int timeout_ms);
/* L118 U5: panel_request that also receives a file descriptor sent with the reply (SCM_RIGHTS, "panel lease"): *fd is
 * the received descriptor (O_CLOEXEC, the caller closes it) or -1 when the reply carried none; extra descriptors are
 * closed.  Same returns and bound as panel_request; on an error *fd is -1. */
int panel_request_fd(const char *socket_path, const char *line, char *reply, size_t n, int *fd, int timeout_ms);

/* The control socket of id's panel instance (see above).  0 with the path; -ENOENT: no socket matching the template
 * answers "owner" or "standby" (no live panel instance of that id) within timeout_ms; -EEXIST: more than one does
 * (path holds the first); -EINVAL: a bad id or template; -ENAMETOOLONG.  R3: timeout_ms bounds the whole resolution
 * (each probe gets what is left; once it is spent the sockets left are not probed). */
int panel_resolve(const char *tmpl, const char *id, char *path, size_t n, int timeout_ms);

/* This instance's id: explicit (--panel-id) if given; else the leading digits of the control socket's directory
 * ("/run/qdev-host/102-gpu0r/control.sock" -> "102"); else the digits after "VM" in the VM name ("VM102-gpu0r").
 * 0 with the id, -ENOENT when none can be derived, -EINVAL for an invalid explicit id. */
int panel_id_derive(const char *explicit_id, const char *control_path, const char *vm_name, char *id, size_t n);

/* qdev-panelctl switch: move the panel to target.
 *   1. The target's instance must answer (else nothing is touched).
 *   2. Already the owner: done.
 *   3. The recorded owner (display-owner) is asked to "panel release"; an owner with no live instance (stale record,
 *      dead process) is skipped and the target takes the panel directly.
 *   4. The target is asked to "panel take".  When that fails after a release, the previous owner is asked to
 *      "panel take" again (rollback); a refused or failed release is rolled back the same way.
 * "panel status" is bounded by timeout_ms; "panel release" and "panel take" by transition_ms (L124 D-PANELCTL-TIMEOUT:
 * an instance answers them once its DRM side ended, and the kernel holds that for as long as another DRM client holds a
 * modeset lock - 3.6-32 s on the stand, boot series 03-09; PANEL_TRANSITION_MS by default).  msg receives one line for
 * the operator.
 * Returns PANEL_SWITCH_OK, PANEL_SWITCH_FAILED (refused; the panel is with its previous owner, or with nobody when
 * there was none), PANEL_SWITCH_ROLLBACK_FAILED (the previous owner did not take the panel back: it may be dark). */
enum { PANEL_SWITCH_OK = 0, PANEL_SWITCH_FAILED = 1, PANEL_SWITCH_ROLLBACK_FAILED = 2 };
#define PANEL_TRANSITION_MS 60000
int panel_switch(const char *owner_file, const char *tmpl, const char *target, int timeout_ms, int transition_ms,
                 char *msg, size_t n);
#endif
