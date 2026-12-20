#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Off-node tests of qdev_pve's backend-report reader (`_parse_backend_report`) and the qdevctl reload health gate
that reads it (`device_reload`): D-L165-RECOVERY-FLAG r2 (REWORK 20261220T004043Z, class sweep).

  python3 tests/pve/test_backend_report.py

The report contract (qdev-host's reload admission, R3): the plugin's structured key=value fields come first; the
structured prefix ends at the first token that begins with path= (its value is unquoted and may hold spaces) or holds
a quote.  A gate reads only that prefix, and a field it reads must occur there once.  The reports below follow the
uniq-vgpu layout (plugins/uniq-vgpu/uniq-vgpu.c pvg_backend_report).

qdev_pve runs as is.  Its control-socket client (`control_cmd`) is replaced by a DOUBLE scoped to this file that
answers `abi`, `backend` and `reload` from scripted sequences (a reply line, or an exception the client raises) and
records every command line it was given.  Not evidence for qdev-host or a plugin; tools/test-reload-guard.sh covers
the host's own reader.

r3 (REWORK 20261220T010202Z): every exit of device_reload after the reload command was sent goes through the
rollback (the saved target, the original flags) unless qdev-host refused it before any change; the banner is read
independently of the structured prefix, whose boundary is found on the original tokens.

r4 (REWORK 20261220T012941Z): ClientTest and SocketReloadTest run the PRODUCTION control_cmd against real unix-socket
peers (Peer: one scripted reply per connection, written as given, so with or without the newline that qdev-host ends
every reply with): EOF before that newline is no reply; a required health field missing is a failed health check, not
a 0.  PIN-0 (L162): after a plugin refusal ("err reload: <errno> (...)") the report decides whether to roll back;
coordinator ruling 2026-12-20: no rollback only with the same process (socket identity), exactly one
device_available=1, path= PREV and reloads= unchanged (uniq-vgpu.c 7834, the only increment).

D-L165-PATH-QUOTE (option E): path= is one token; its value is the served file with '%', "'", the bytes <= 0x20 and
0x7f written %XX (two upper-case hex digits), "?" for no library.  The reader decodes it; a malformed or
non-canonical encoding is an ambiguous report; "?" names no rollback target; a decoded target the reload verb cannot
carry (a byte <= 0x20 or 0x7f) is refused before anything is sent (P-6..P-8, G-25..G-28, S-9).

PATH-QUOTE r2 (audit REWORK 20261220T073327Z): the path= field is validated whole, to the next token boundary (the
next token of the report's token form); a raw space inside it makes the report ambiguous: refused before the reload,
rolled back after a plugin refusal (P-2 in the canonical escaped form, P-9, S-10, S-11).  control_cmd removes only
the framing newline of a reply, so a path ending in U+00A0 survives in the reload acknowledgement (C-6, S-12).

PATH-QUOTE r3 (audit REWORK 20261220T074955Z): the layout after path= is the producer's fixed one (uniq-vgpu.c
pvg_backend_report): the encoded path, then exactly " irq_msi_disabled_raises=<uint64> banner='...".  A raw space
followed by words that look like fields ("/opt/Previous b=1", a duplicate of the real irq field) is malformed:
refused before the reload, rolled back to the saved target after a plugin refusal (P-10, P-12, S-13, S-14); the
canonical escaped forms and the ordinary path are the positive controls (P-11, S-14); the suffix inside the quoted
values fails closed (P-13).
"""
import importlib.machinery, importlib.util, os, shutil, socket, sys, tempfile, threading, unittest

HERE = os.path.dirname(os.path.abspath(__file__))
PVE = os.path.abspath(os.path.join(HERE, "..", "..", "pve"))


def load():
    loader = importlib.machinery.SourceFileLoader("qdev_pve_br", os.path.join(PVE, "qdev_pve.py"))
    spec = importlib.util.spec_from_loader("qdev_pve_br", loader)
    mod = importlib.util.module_from_spec(spec)
    loader.exec_module(mod)
    return mod


def report(reloads=1, gen=2, errs=0, gpur=0, extra="", path="/opt/uvg/qmetal/libmlapi.so", banner="libmlapi test"):
    """a uniq-vgpu-layout backend reply: structured fields, path=, the irq_* tokens, the quoted values"""
    return (f"ok envelope=pvg-envelope-1 reloads={reloads} handshake_gen={gen} qmu_errors={errs} gpu_restarts={gpur} "
            f"lmid=-1 instance=0x1 device_available=1 state_handover=1 handover_flush=1{extra} gpu_uuid=? gpu_pci=? "
            f"device_lost=? path={path} irq_msi_disabled_raises=0 banner='{banner}' last_reload_error=''")


def enc(path):
    """the report's path= encoding (D-L165-PATH-QUOTE, option E; the contract's rule, as uniq-vgpu's
    pvg_backend_report must write it): %XX, two upper-case hex digits, for '%', "'", every byte <= 0x20 and 0x7f"""
    return "".join(f"%{ord(c):02X}" if c in "%'" or ord(c) <= 0x20 or ord(c) == 0x7f else c for c in path)


class ParseTest(unittest.TestCase):
    def setUp(self):
        self.Q = load()

    def test_p6_encoded_path_decodes(self):
        # D-L165-PATH-QUOTE: path= is one token; its value decodes to the served file
        for path in ("/x/a b'c%d\t\x7f\n/libmlapi.so", "/x/\u00e9/libmlapi.so", "/x/a\u00a0b/libmlapi.so",
                     "/opt/uvg/qmetal/libmlapi.so"):
            with self.subTest(path=path):
                r = self.Q._parse_backend_report(report(path=enc(path), errs=3))
                self.assertEqual(r["path"], path)
                self.assertEqual(r["qmu_errors"], "3")

    def test_p7_malformed_path_encoding_is_ambiguous(self):
        # a '%' without two upper-case hex digits, an encoding of a byte the rule writes literally (not the
        # producer's form), or an unencoded quote: an ambiguous report, never a guessed path
        for v in ("/x/a%2", "/x/a%2/lib.so", "/x/a%zz.so", "/x/a%2a.so", "/x/a%41.so", "/x/a'b.so", "/x/%"):
            with self.subTest(v=v):
                with self.assertRaises(self.Q.QdevError):
                    self.Q._parse_backend_report(report(path=v))

    def test_p8_no_library(self):
        # "?": the plugin reports no library (none loaded, or a file name whose encoding does not fit the report)
        self.assertNotIn("path", self.Q._parse_backend_report(report(path="?")))

    def test_p1_layout(self):
        r = self.Q._parse_backend_report(report(reloads=4, gen=7, errs=3, gpur=1))
        self.assertEqual((r["reloads"], r["handshake_gen"], r["qmu_errors"], r["gpu_restarts"]), ("4", "7", "3", "1"))
        self.assertEqual(r["path"], "/opt/uvg/qmetal/libmlapi.so")
        # the banner reader is unchanged (diagnostic only: "backend now: ..."); it keeps the later quoted values
        self.assertTrue(r["banner"].startswith("libmlapi test'"), r["banner"])

    def test_p2_path_words_are_not_fields(self):
        # a library path with spaces, in the producer's canonical form (option E: one token, the spaces %20): its
        # words are not structured fields, and it decodes whole (PATH-QUOTE r2, audit REWORK 20261220T073327Z
        # finding 1: P-2 expected the first word of a raw path)
        path = "/x/a qmu_errors=0 handshake_gen=9 b/libmlapi.so"
        r = self.Q._parse_backend_report(report(errs=3, gen=2, path=enc(path)))
        self.assertEqual((r["qmu_errors"], r["handshake_gen"]), ("3", "2"))
        self.assertEqual(r["path"], path)

    def test_p9_raw_space_in_the_path_field_is_malformed(self):
        # PATH-QUOTE r2 (finding 1): the path= field runs to the next token boundary - the next token that has the
        # report's token form (KEY=VALUE, KEY [a-z][a-z0-9_]*, VALUE plain; or KEY='... where the quoted values
        # begin).  A word in between is part of an unencoded value: a raw space, never the producer's form, so the
        # whole report is ambiguous (QdevError), never its first word taken as the path
        for raw in ("/x/a b/libmlapi.so", "/opt/Previous Build/libmlapi.so",
                    "/x/a qmu_errors=0 handshake_gen=9 b/libmlapi.so", "/x/a 'b", "? b", "/x/a x=1/lib.so"):
            with self.subTest(raw=raw):
                with self.assertRaises(self.Q.QdevError):
                    self.Q._parse_backend_report(report(path=raw))

    # PATH-QUOTE r3 (audit REWORK 20261220T074955Z): raw-space values whose later words have the token form,
    # including a duplicate of the producer's real field after path= (irq_msi_disabled_raises, pvg-intx.c
    # pvg_irq_line_irq_report), and a raw quote that imitates the whole suffix
    RAW_TOKEN_LIKE = ("/opt/Previous b=1", "/opt/Previous irq_msi_disabled_raises=5",
                      "/opt/Previous irq_msi_disabled_raises=5 banner='x")

    def test_p10_raw_space_before_token_like_words_is_malformed(self):
        # the producer's layout after path= is fixed (uniq-vgpu.c pvg_backend_report): the one encoded path token,
        # then exactly " irq_msi_disabled_raises=<uint64> banner='...".  A raw space followed by words that look like
        # fields is still a raw space: the report is ambiguous, never "/opt/Previous"
        for raw in self.RAW_TOKEN_LIKE:
            with self.subTest(raw=raw):
                with self.assertRaises(self.Q.QdevError):
                    self.Q._parse_backend_report(report(path=raw))

    def test_p11_the_canonical_forms_decode_whole(self):
        # positive controls: the same names in the producer's canonical form decode whole; the ordinary path as is
        for path in self.RAW_TOKEN_LIKE + ("/opt/Previous",):
            with self.subTest(path=path):
                self.assertEqual(self.Q._parse_backend_report(report(path=enc(path)))["path"], path)

    def test_p12_the_producer_suffix_is_required(self):
        # a path= token not followed by the producer's suffix (no irq_msi_disabled_raises=<digits>, a non-decimal
        # one, another token between, a doubled real field, no banner after it) is not the producer's layout
        tail = " irq_msi_disabled_raises=0 banner='b' last_reload_error=''"
        for rest in (" banner='b' last_reload_error=''", " irq_msi_disabled_raises=x banner='b'",
                     " irq_msi_disabled_raises= banner='b'", " b=1" + tail,
                     " irq_msi_disabled_raises=5" + tail, " irq_msi_disabled_raises=0", ""):
            with self.subTest(rest=rest):
                with self.assertRaises(self.Q.QdevError):
                    self.Q._parse_backend_report("ok reloads=1 qmu_errors=0 path=/opt/Previous" + rest)
        r = self.Q._parse_backend_report("ok reloads=1 qmu_errors=0 path=/opt/Previous" + tail)
        self.assertEqual(r["path"], "/opt/Previous")

    def test_p13_suffix_inside_the_quoted_values_fails_closed(self):
        # the banner (any text) holding the suffix: the field read up to the LAST suffix then holds raw spaces, so
        # the report is refused (fail closed), never a shorter or longer path guessed
        with self.assertRaises(self.Q.QdevError):
            self.Q._parse_backend_report(report(path="/opt/Previous",
                                                banner="x irq_msi_disabled_raises=1 banner='y"))

    def test_p3_duplicate_structured_field(self):
        with self.assertRaises(self.Q.QdevError):
            self.Q._parse_backend_report(report(errs=1, extra=" qmu_errors=0"))

    def test_p4_quoted_text_without_path(self):
        r = self.Q._parse_backend_report("ok reloads=2 qmu_errors=1 banner='quoted qmu_errors=0 text' tail=9")
        self.assertEqual(r["qmu_errors"], "1")
        self.assertEqual(r["banner"], "quoted qmu_errors=0 text' tail=9")   # the banner reader as before
        self.assertNotIn("tail", r)

    def test_p5_marker_inside_the_boundary_token(self):
        # an inert field whose token holds a quote, with the banner marker inside it: that token ends the prefix
        # whole (nothing of it is a field), and the banner is the one that starts a token
        r = self.Q._parse_backend_report("ok reloads=1 note=xbanner='y qmu_errors=0 path=/x/lib.so banner='b' "
                                         "last_reload_error=''")
        self.assertEqual(r.get("reloads"), "1")
        self.assertNotIn("note", r)
        self.assertNotIn("qmu_errors", r)
        self.assertNotIn("path", r)
        self.assertTrue(r.get("banner", "").startswith("b'"), r.get("banner"))


class HealthGateTest(unittest.TestCase):
    """device_reload: the health gate, and every exit after the reload command was sent, against scripted replies"""
    PREV, NEW = "/opt/a/libmlapi.so", "/x/b/libmlapi.so"
    FLAGS = " --reset --allow-unflushed"   # the original flags, which the rollback must repeat

    def setUp(self):
        self.Q = load()
        # the client's "sent, no reply" error (r3); a plain QdevError where it does not exist yet
        self.NoReply = getattr(self.Q, "QdevNoReplyError", self.Q.QdevError)
        self.sent = []
        self.script = {}

        def control_cmd(path, line, timeout=5.0):
            self.sent.append(line)
            seq = self.script.get(line.split()[0], ["err unknown"])
            r = seq.pop(0) if len(seq) > 1 else seq[0]   # in order, the last one repeated
            if isinstance(r, Exception):
                raise r
            return r

        self.Q.control_cmd = control_cmd
        # r4: the control socket's identity, in call order (the last one repeated): before the reload, then after
        # the post-err report read; one process unless a test says otherwise
        self.ident = [("dev", 1, 0)]

        def control_identity(path):
            return self.ident.pop(0) if len(self.ident) > 1 else self.ident[0]

        self.Q._control_identity = control_identity

    def reload(self, rep1, reload=None, abi=None, rep0=None, reset=True, new=None):
        """device_reload NEW (or new) with FLAGS (without --reset when reset is False); (its progress lines or None,
        the exception it raised or None)"""
        new = new or self.NEW
        self.script = {"abi": abi or ["ok envelope-1 test-plugin 0.1"],
                       "backend": [rep0 or report(reloads=1, gen=2, errs=0, path=self.PREV), rep1],
                       "reload": reload or [f"ok reloaded {new} (reset)", f"ok reloaded {self.PREV} (reset)"]}
        try:
            return self.Q.device_reload("/ctl", new, reset=reset, allow_unflushed=True), None
        except Exception as e:   # noqa: BLE001 - which exception escaped is part of the result
            return None, e

    def reloads(self):
        return [s for s in self.sent if s.startswith("reload ")]

    def assert_rolled_back(self, out, err, why):
        self.assertIsNone(err, f"device_reload raised instead of rolling back: {err}")
        self.assertEqual(self.reloads(), [f"reload {self.NEW}{self.FLAGS}", f"reload {self.PREV}{self.FLAGS}"])
        self.assertTrue(any("HEALTH-GATE FAIL" in o and why in o for o in out), out)

    def test_g1_new_error_behind_a_path_word_rolls_back(self):
        # after the reload the backend reports one new QMU error; a word of its path reads qmu_errors=0 (PATH-QUOTE r2:
        # in the producer's canonical form, %20; the same path written raw is an ambiguous report, P-9 / S-11)
        out, err = self.reload(report(reloads=2, gen=3, errs=1, path=enc("/x/b qmu_errors=0 c/libmlapi.so")))
        self.assert_rolled_back(out, err, "new QMU [ERROR]")

    def test_g2_duplicate_field_before_the_reload_sends_no_reload(self):
        out, err = self.reload(report(reloads=2, gen=3), rep0=report(errs=1, extra=" qmu_errors=1", path=self.PREV))
        self.assertIsInstance(err, self.Q.QdevError)
        self.assertEqual(self.reloads(), [])

    def test_g3_clean_reload_passes(self):
        out, err = self.reload(report(reloads=2, gen=3, errs=0))
        self.assertIsNone(err, err)
        self.assertTrue(any(o.startswith("HEALTH-GATE PASS") for o in out), out)
        self.assertEqual(self.reloads(), [f"reload {self.NEW}{self.FLAGS}"])

    def test_g4_duplicate_after_the_reload_rolls_back(self):
        # the post-reload report holds two equal QMU error counts, each one new error
        out, err = self.reload(report(reloads=2, gen=3, errs=1, extra=" qmu_errors=1"))
        self.assert_rolled_back(out, err, "post-reload health check failed")

    def test_g5_non_integer_counter_after_the_reload_rolls_back(self):
        out, err = self.reload(report(reloads=2, gen=3).replace(" qmu_errors=0 ", " qmu_errors=? "))
        self.assert_rolled_back(out, err, "post-reload health check failed")

    def test_g6_report_refused_after_the_reload_rolls_back(self):
        out, err = self.reload("err backend report unsupported by plugin")
        self.assert_rolled_back(out, err, "post-reload health check failed")

    def test_g7_envelope_unreadable_after_the_reload_rolls_back(self):
        out, err = self.reload(report(reloads=2, gen=3), abi=["ok envelope-1 test-plugin 0.1", "err abi unreadable"])
        self.assert_rolled_back(out, err, "post-reload health check failed")

    def test_g8_report_timeout_after_the_reload_rolls_back(self):
        out, err = self.reload(self.NoReply("control socket /ctl: timed out"))
        self.assert_rolled_back(out, err, "post-reload health check failed")

    def test_g9_no_reply_to_the_reload_rolls_back(self):
        # the reload was sent and no reply came back: it may have run
        out, err = self.reload(report(reloads=2, gen=3),
                               reload=[self.NoReply("control socket /ctl: timed out"), f"ok reloaded {self.PREV}"])
        self.assert_rolled_back(out, err, "no reply to the reload")

    def test_g10_reload_not_sent_no_rollback(self):
        # the client failed before it connected: nothing was sent, nothing to roll back
        out, err = self.reload(report(reloads=2, gen=3),
                               reload=[self.Q.QdevError("control socket not found: /ctl")])
        self.assertIsInstance(err, self.Q.QdevError)
        self.assertEqual(self.reloads(), [f"reload {self.NEW}{self.FLAGS}"])

    def test_g11_non_integer_counter_before_the_reload_sends_no_reload(self):
        out, err = self.reload(report(reloads=2, gen=3),
                               rep0=report(path=self.PREV).replace(" handshake_gen=2 ", " handshake_gen=? "))
        self.assertIsInstance(err, self.Q.QdevError)   # a clean qdevctl error, not a ValueError
        self.assertEqual(self.reloads(), [])

    def test_g12_failing_rollback_is_reported(self):
        out, err = self.reload(report(reloads=2, gen=3, errs=1),
                               reload=[f"ok reloaded {self.NEW} (reset)", self.Q.QdevError("control socket /ctl: gone")])
        self.assertIsInstance(err, self.Q.QdevError)
        self.assertIn(f"rollback to {self.PREV} FAILED", str(err))
        self.assertEqual(self.reloads(), [f"reload {self.NEW}{self.FLAGS}", f"reload {self.PREV}{self.FLAGS}"])

    def assert_no_change(self, reply):
        """qdev-host refused the reload before calling the plugin's reload: device_reload raises a QdevError that
        carries the reply, and sends NO further command (no rollback, no health read)"""
        out, err = self.reload(report(reloads=2, gen=3), reload=[reply, f"ok reloaded {self.PREV}"])
        self.assertIsInstance(err, self.Q.QdevError)
        self.assertIn(reply, str(err))
        self.assertEqual(self.sent, ["abi", "backend", f"reload {self.NEW}{self.FLAGS}"])

    def test_g13_refused_reload_no_rollback(self):
        self.assert_no_change("err reload refused: a vfio-user client (guest) is attached; an in-process reload "
                              "leaves the guest GPU uninitialized (RELOAD-LIVE-REINIT)")

    def test_g_busy_no_rollback(self):
        # coordinator ruling 2026-12-20: a rollback after busy races the other reload (PREV over its result)
        self.assert_no_change("err reload busy: another reload is in progress")

    def test_g14_other_no_change_replies_no_rollback(self):
        # qdev-host.c (83eacb4): 2648 <- 2636 quiesce refused before v2.reload; 2833; 2834; 2674 (QMP stop failed);
        # 3045 (an unknown verb)
        for reply in ("err quiesce refused", "err reload unsupported by plugin",
                      "err usage: reload PATH [--reset] [--allow-guest-gpu-loss] [--allow-unflushed] [--vm-paused]",
                      "err reload refused: the guest's vCPUs could not be stopped over QMP: thread: EAGAIN",
                      "err unknown command (screendump FILE | frame | stats)"):
            with self.subTest(reply=reply):
                self.sent = []
                self.assert_no_change(reply)

    def unavailable(self, path=None):
        """the report of a device whose reload failed after its Session stopped serving (device_available=0)"""
        return report(reloads=1, gen=2, path=path or self.PREV).replace(" device_available=1 ", " device_available=0 ")

    def test_g15_failed_reload_rolls_back(self):
        # the plugin's reload ran and failed (qdev-host.c 2663), or ran with the VM left paused (2695): rollback.
        # PIN-0 (L162): in the narrow race finishSuspend writes extension tag 10 and every willResume refuses it, the
        # plugin's own rollback instance too: the device ends unavailable with stage=rollback (uniq-vgpu.c 7798:
        # pvg_resume_from_blob -EPROTO); qdevctl's rollback then reaches device_available=0, which qdev-host admits as
        # a recovery (a fresh Session)
        for reply, after in (
                ("err reload: Input/output error (device unavailable: session_create failed (Input/output error))",
                 self.unavailable()),
                ("err reload: Protocol error (device unavailable: rollback failed (Protocol error))", self.unavailable()),
                ("err reload: backend reloaded, but the guest's vCPUs could not be continued over QMP (x): "
                 "VM left paused", report(reloads=2, gen=3, path=self.NEW))):
            with self.subTest(reply=reply):
                self.sent = []
                out, err = self.reload(after, reload=[reply, f"ok reloaded {self.PREV}"])
                self.assertIsNone(err, err)
                self.assertEqual(self.reloads(), [f"reload {self.NEW}{self.FLAGS}", f"reload {self.PREV}{self.FLAGS}"])

    def assert_unchanged_no_rollback(self, reply, new=None):
        """the report after REPLY shows the device unchanged: device_reload raises a QdevError that carries the reply
        and "no rollback", and sends no further reload"""
        new = new or self.NEW
        out, err = self.reload(report(reloads=1, gen=2, path=self.PREV), reload=[reply, f"ok reloaded {self.PREV}"],
                               new=new)
        self.assertIsInstance(err, self.Q.QdevError)
        self.assertIn(reply, str(err))
        self.assertIn("no rollback", str(err))
        self.assertEqual(self.sent, ["abi", "backend", f"reload {new}{self.FLAGS}", "backend"])

    def test_g21_plugin_refusal_before_any_change_no_rollback(self):
        # (a) r4 (PIN-0, L162; coordinator ruling 2026-12-20): the plugin's own refusals reach qdev-host's generic
        # reply (2663) "err reload: <errno> (<last_reload_error>)", and the errno names no outcome (EBUSY: willSuspend
        # refused, uniq-vgpu.c 7692, or the scaler drain, 3373; EINVAL: a malformed target, 7576).  The report after
        # the reply decides: the same process, exactly one device_available=1, path= the previous library and
        # reloads= equal to rep0's -> raise, no rollback (a rollback would hand the unchanged library's state over to
        # itself: the PIN-0 race once more)
        for reply in ("err reload: Device or resource busy",
                      "err reload: Device or resource busy (a scaler transform is still in execution after 1000 ms "
                      "(1 admitted); its Session and host work stay held until it ends)",
                      "err reload: Invalid argument (reload target /x/b,gpu=: empty path or malformed ,gpu= selector)"):
            with self.subTest(reply=reply):
                self.sent = []
                self.assert_unchanged_no_rollback(reply)

    def test_g23_same_path_new_contents_switched_rolls_back(self):
        # (b) a reload of the SAME path (new file contents) that switched: path= is the previous one, but reloads= is
        # rep0's + 1 (uniq-vgpu.c 7834, the RELOAD OK terminal; qdev-host then replied "backend reloaded, but ... VM
        # left paused", 2695).  A plugin's generic err after a counted switch is rolled back the same way.
        for reply in ("err reload: backend reloaded, but the guest's vCPUs could not be continued over QMP (x): "
                      "VM left paused", "err reload: Device or resource busy"):
            with self.subTest(reply=reply):
                self.sent = []
                out, err = self.reload(report(reloads=2, gen=3, path=self.PREV), new=self.PREV,
                                       reload=[reply, f"ok reloaded {self.PREV}"])
                self.assertIsNone(err, err)
                self.assertEqual(self.reloads(), [f"reload {self.PREV}{self.FLAGS}"] * 2)

    def test_g24_plugin_self_rollback_no_rollback(self):
        # (c) per the code: the plugin's own ROLLBACK OK (uniq-vgpu.c 7786) sets qmu_path back to the previous library
        # (7785) and returns the successor's error without reaching reload_count++ (7834, its only writer), so the
        # report shows path= PREV, device_available=1 and reloads= equal to rep0's: the previous library serves
        self.assert_unchanged_no_rollback(
            "err reload: Protocol error (rolled back: the successor could not resume the suspend state (Protocol "
            "error); the previous library serves: /opt/a/libmlapi.so (refused: /x/b/libmlapi.so))")

    def test_g22_plugin_refusal_with_an_unknown_state_rolls_back(self):
        # the report after the reply does not show the device unchanged: the rollback, as before
        nr = self.NoReply("control socket /ctl: timed out")
        same = report(path=self.PREV)
        one = [("dev", 1, 0)]
        for name, after, rep0, ident in (
                ("no reply (timeout)", nr, None, one), ("refused", "err backend report unsupported by plugin", None, one),
                ("no device_available", same.replace(" device_available=1 ", " "), None, one),
                ("two device_available", report(path=self.PREV, extra=" device_available=1"), None, one),
                ("another library", report(path=self.NEW), None, one), ("unavailable", self.unavailable(), None, one),
                ("no reloads after", same.replace(" reloads=1 ", " "), None, one),
                ("two reloads after", report(path=self.PREV, extra=" reloads=1"), None, one),
                ("reloads not an integer", same.replace(" reloads=1 ", " reloads=? "), None, one),
                ("no reloads before", same, same.replace(" reloads=1 ", " "), one),
                ("another process", same, None, [("dev", 1, 0), ("dev", 2, 0)]),
                ("socket identity unreadable", same, None, [None])):
            with self.subTest(after=name):
                self.sent = []
                self.ident = list(ident)
                out, err = self.reload(after, rep0=rep0,
                                       reload=["err reload: Device or resource busy", f"ok reloaded {self.PREV}"])
                self.assertIsNone(err, err)
                self.assertEqual(self.reloads(), [f"reload {self.NEW}{self.FLAGS}", f"reload {self.PREV}{self.FLAGS}"])

    def test_g16_required_field_missing_before_the_reload_sends_no_reload(self):
        for key in ("qmu_errors", "gpu_restarts", "handshake_gen"):
            with self.subTest(key=key):
                self.sent = []
                rep0 = " ".join(t for t in report(path=self.PREV).split() if not t.startswith(key + "="))
                out, err = self.reload(report(reloads=2, gen=3), rep0=rep0)
                self.assertIsInstance(err, self.Q.QdevError)
                self.assertIn(key, str(err))
                self.assertEqual(self.reloads(), [])

    def test_g17_required_field_missing_after_the_reload_rolls_back(self):
        for key in ("qmu_errors", "gpu_restarts", "handshake_gen"):
            with self.subTest(key=key):
                self.sent = []
                rep1 = " ".join(t for t in report(reloads=2, gen=3).split() if not t.startswith(key + "="))
                out, err = self.reload(rep1)
                self.assert_rolled_back(out, err, key)

    def test_g18_optional_fields_may_be_absent(self):
        # reloads (the progress line) and banner (display) are optional; handshake_gen is compared, so required,
        # only for a --reset reload.  PATH-QUOTE r3: a report with path= carries the producer's fixed suffix after it
        # (irq_msi_disabled_raises, banner); the banner's absence is exercised on the post-reload report, which
        # needs no path=
        drop = ("reloads=", "handshake_gen=")
        rep = " ".join(t for t in report(path=self.PREV, banner="b").split() if not t.startswith(drop))
        drop1 = drop + ("path=", "irq_msi_disabled_raises=", "banner=", "last_reload_error=")
        out, err = self.reload(" ".join(t for t in report(banner="b").split() if not t.startswith(drop1)), rep0=rep,
                               reset=False, reload=[f"ok reloaded {self.NEW}"])
        self.assertIsNone(err, err)
        self.assertTrue(any(o.startswith("HEALTH-GATE PASS") for o in out), out)

    def test_g19_no_rollback_target_sends_no_reload(self):
        # the rollback is requested but the report names no library: refused before anything is sent
        rep0 = " ".join(t for t in report().split() if not t.startswith("path="))
        out, err = self.reload(report(reloads=2, gen=3), rep0=rep0)
        self.assertIsInstance(err, self.Q.QdevError)
        self.assertEqual(self.reloads(), [])

    def test_g25_rollback_target_the_verb_cannot_carry_sends_nothing(self):
        # D-L165-PATH-QUOTE: the decoded rollback target holds a byte the reload verb cannot carry as one argument
        # (qdev-host splits the verb on " \t", a newline ends the command; the other control bytes and 0x7f are
        # refused with them): refused before anything is sent, as a missing target is (G-19)
        for prev in ("/opt/a b/libmlapi.so", "/opt/a\tb/libmlapi.so", "/opt/a\nb/libmlapi.so",
                     "/opt/a\x01b/libmlapi.so", "/opt/a\x7fb/libmlapi.so", "/opt/a\ufffdb/libmlapi.so"):
            with self.subTest(prev=prev):
                self.sent = []
                out, err = self.reload(report(reloads=2, gen=3), rep0=report(reloads=1, gen=2, path=enc(prev)))
                self.assertIsInstance(err, self.Q.QdevError)
                self.assertIn("rollback target", str(err))
                self.assertEqual(self.reloads(), [])
        # without the rollback no target is needed: the reload goes out
        self.sent = []
        self.script = {"abi": ["ok envelope-1 test-plugin 0.1"],
                       "backend": [report(reloads=1, gen=2, path=enc("/opt/a b/libmlapi.so")), report(reloads=2, gen=3)],
                       "reload": [f"ok reloaded {self.NEW} (reset)"]}
        out = self.Q.device_reload("/ctl", self.NEW, reset=True, allow_unflushed=True, rollback=False)
        self.assertEqual(self.reloads(), [f"reload {self.NEW}{self.FLAGS}"])
        self.assertTrue(any(o.startswith("HEALTH-GATE PASS") for o in out), out)

    def test_g26_rollback_and_pin0_use_the_decoded_target(self):
        prev = "/opt/a%b/libmlapi.so"   # a '%' the verb carries as is
        rep0 = report(reloads=1, gen=2, path=enc(prev))
        # (a) a failed reload is rolled back to the decoded file
        out, err = self.reload(self.unavailable(path=enc(prev)), rep0=rep0,
                               reload=["err reload: Input/output error (device unavailable: session_create failed "
                                       "(Input/output error))", f"ok reloaded {prev} (reset)"])
        self.assertIsNone(err, err)
        self.assertEqual(self.reloads(), [f"reload {self.NEW}{self.FLAGS}", f"reload {prev}{self.FLAGS}"])
        # (b) PIN-0: the report after a plugin refusal names the same decoded file, unchanged: no rollback
        self.sent = []
        out, err = self.reload(rep0, rep0=rep0, reload=["err reload: Device or resource busy", f"ok reloaded {prev}"])
        self.assertIsInstance(err, self.Q.QdevError)
        self.assertIn("no rollback", str(err))
        self.assertEqual(self.reloads(), [f"reload {self.NEW}{self.FLAGS}"])

    def test_g27_malformed_path_encoding(self):
        # before the reload: an ambiguous report raises, nothing sent
        out, err = self.reload(report(reloads=2, gen=3), rep0=report(path="/opt/a%2"))
        self.assertIsInstance(err, self.Q.QdevError)
        self.assertEqual(self.reloads(), [])
        # after a plugin refusal: an ambiguous report is an unknown state -> the rollback
        self.sent = []
        out, err = self.reload(report(reloads=1, gen=2, path="/opt/a%zz"),
                               reload=["err reload: Device or resource busy", f"ok reloaded {self.PREV}"])
        self.assertIsNone(err, err)
        self.assertEqual(self.reloads(), [f"reload {self.NEW}{self.FLAGS}", f"reload {self.PREV}{self.FLAGS}"])

    def test_g28_unreportable_library_is_no_rollback_target(self):
        # path=? (no library, or a file name whose encoding does not fit the report): no target, nothing sent
        out, err = self.reload(report(reloads=2, gen=3), rep0=report(path="?"))
        self.assertIsInstance(err, self.Q.QdevError)
        self.assertIn("no rollback target", str(err))
        self.assertEqual(self.reloads(), [])

    def test_g20_success_reply_must_name_the_library(self):
        # a complete line that is not "ok reloaded PATH": not a success (qdev-host.c reload_reply 2649)
        out, err = self.reload(report(reloads=2, gen=3), reload=["ok", f"ok reloaded {self.PREV}"])
        self.assert_rolled_back(out, err, "ok")
        self.sent = []
        out, err = self.reload(report(reloads=2, gen=3, errs=1), reload=[f"ok reloaded {self.NEW} (reset)", "ok"])
        self.assertIsInstance(err, self.Q.QdevError)
        self.assertIn(f"rollback to {self.PREV} FAILED", str(err))


class ClientTest(unittest.TestCase):
    """the production control_cmd against real unix sockets: a failure before it connected (nothing sent) is a plain
    QdevError; one after it connected (the command may have reached qdev-host) is a QdevNoReplyError (r3)"""

    def setUp(self):
        self.Q = load()
        self.dir = tempfile.mkdtemp(prefix="qdev-br-")
        self.addCleanup(shutil.rmtree, self.dir, True)
        self.path = os.path.join(self.dir, "control.sock")

    def serve(self, reply):
        """a listener that reads one line and answers REPLY (None: never answers); its thread is joined at cleanup"""
        srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        srv.bind(self.path)
        srv.listen(1)
        done = threading.Event()

        def run():
            c, _ = srv.accept()
            with c:
                c.recv(4096)
                if reply is not None:
                    c.sendall((reply + "\n").encode())
                else:
                    done.wait(5)
            srv.close()

        t = threading.Thread(target=run)
        t.start()
        self.addCleanup(t.join, 5)
        self.addCleanup(done.set)

    def test_c1_missing_socket_is_not_sent(self):
        with self.assertRaises(self.Q.QdevError) as cm:
            self.Q.control_cmd(self.path, "backend", timeout=0.5)
        self.assertNotIsInstance(cm.exception, self.Q.QdevNoReplyError)

    def test_c2_refused_connect_is_not_sent(self):
        s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        s.bind(self.path)   # bound, never listening: connect is refused
        self.addCleanup(s.close)
        with self.assertRaises(self.Q.QdevError) as cm:
            self.Q.control_cmd(self.path, "backend", timeout=0.5)
        self.assertNotIsInstance(cm.exception, self.Q.QdevNoReplyError)

    def test_c3_timeout_after_connect_is_no_reply(self):
        self.serve(None)
        with self.assertRaises(self.Q.QdevNoReplyError):
            self.Q.control_cmd(self.path, "reload /x/a.so", timeout=0.3)

    def test_c4_reply(self):
        self.serve("ok reloaded /x/a.so")
        self.assertEqual(self.Q.control_cmd(self.path, "reload /x/a.so", timeout=2.0), "ok reloaded /x/a.so")

    def test_c6_only_the_framing_newline_is_removed(self):
        # PATH-QUOTE r2 (audit REWORK 20261220T073327Z finding 2): the reply is the line before qdev-host's framing
        # newline, exactly; a path ending in U+00A0 (literal in the report and on the reload verb) or a trailing
        # space is part of it, not whitespace to strip
        for i, reply in enumerate(("ok reloaded /opt/libmlapi.so\u00a0", "ok reloaded /x/a.so ", "\u00a0ok")):
            with self.subTest(reply=reply):
                path = os.path.join(self.dir, f"c6-{i}.sock")
                peer = Peer(path, {"reload": [(reply + "\n").encode()]})
                try:
                    self.assertEqual(self.Q.control_cmd(path, "reload /x", timeout=2.0), reply)
                finally:
                    peer.close()

    def test_c5_eof_before_the_newline_is_no_reply(self):
        # r4 (REWORK 20261220T012941Z): qdev-host ends every reply with a newline (qdev-host.c ctl_reply 1753); bytes
        # cut off by EOF before it are not a reply
        for i, raw in enumerate((b"ok envelope=review reloads=2 handshake_gen=3", b"ok", b"")):
            with self.subTest(raw=raw):
                path = os.path.join(self.dir, f"c5-{i}.sock")
                peer = Peer(path, {"backend": [raw]})
                try:
                    with self.assertRaises(self.Q.QdevNoReplyError):
                        self.Q.control_cmd(path, "backend", timeout=2.0)
                finally:
                    peer.close()


class Peer:
    """a scripted qdev-host control socket.  control_cmd sends one command per connection; for each, the peer reads
    the command line, records it, writes the next scripted answer for its verb AS GIVEN (bytes, with or without the
    newline that qdev-host ends every reply with, qdev-host.c ctl_reply), and closes the connection"""

    def __init__(self, path, script, rebind_on=()):
        """rebind_on: verbs whose answer comes from ANOTHER socket at the same path (a restarted process): before it
        answers, the peer binds a new socket beside it and renames it over PATH (the path never goes missing)"""
        self.lines = []
        self.path, self.rebind_on = path, rebind_on
        self.script = {k: list(v) for k, v in script.items()}
        self.srv = self.listener(path)
        self.stop = threading.Event()
        self.t = threading.Thread(target=self.run)
        self.t.start()

    @staticmethod
    def listener(path):
        srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        srv.bind(path)
        srv.listen(4)
        srv.settimeout(0.1)
        return srv

    def rebind(self):
        new = self.listener(self.path + ".new")
        os.rename(self.path + ".new", self.path)
        self.srv.close()
        self.srv = new

    def run(self):
        while not self.stop.is_set():
            try:
                c, _ = self.srv.accept()
            except socket.timeout:
                continue
            with c:
                c.settimeout(2.0)
                try:
                    buf = b""
                    while b"\n" not in buf:
                        chunk = c.recv(4096)
                        if not chunk:
                            break
                        buf += chunk
                    line = buf.decode(errors="replace").split("\n", 1)[0]
                    self.lines.append(line)
                    verb = line.split()[0] if line.split() else ""
                    seq = self.script.get(verb, [b"err unknown command\n"])
                    if verb in self.rebind_on:
                        self.rebind()
                    c.sendall(seq.pop(0) if len(seq) > 1 else seq[0])   # in order, the last one repeated
                except OSError:
                    pass
        self.srv.close()

    def close(self):
        self.stop.set()
        self.t.join(5)


class SocketReloadTest(unittest.TestCase):
    """r4 (REWORK 20261220T012941Z): device_reload through the production control_cmd against a scripted unix peer
    that can close a connection before a reply's newline"""
    PREV, NEW, FLAGS = HealthGateTest.PREV, HealthGateTest.NEW, HealthGateTest.FLAGS
    ABI = b"ok envelope=pvg-envelope-1 plugin=uniq-vgpu version=0.3-reload qdp_abi=6\n"

    def setUp(self):
        self.Q = load()
        self.dir = tempfile.mkdtemp(prefix="qdev-sr-")
        self.addCleanup(shutil.rmtree, self.dir, True)
        self.path = os.path.join(self.dir, "control.sock")

    def run_reload(self, rep1, reload, rebind_on=()):
        """device_reload NEW --reset --allow-unflushed; (progress lines or None, exception or None, reloads sent)"""
        peer = Peer(self.path, {"abi": [self.ABI], "backend": [(report(path=self.PREV) + "\n").encode(), rep1],
                                "reload": reload}, rebind_on=rebind_on)
        self.addCleanup(peer.close)
        try:
            out, err = self.Q.device_reload(self.path, self.NEW, reset=True, allow_unflushed=True), None
        except Exception as e:   # noqa: BLE001 - which exception escaped is part of the result
            out, err = None, e
        return out, err, [line for line in peer.lines if line.startswith("reload ")]

    def ok(self, path):
        return f"ok reloaded {path} (reset)\n".encode()

    def assert_rolled_back(self, out, err, sent, why):
        self.assertIsNone(err, f"device_reload raised instead of rolling back: {err}")
        self.assertEqual(sent, [f"reload {self.NEW}{self.FLAGS}", f"reload {self.PREV}{self.FLAGS}"])
        self.assertTrue(any("HEALTH-GATE FAIL" in o and why in o for o in out), out)

    def test_s1_peer_closes_mid_report_rolls_back(self):
        # (a): the auditor's probe, a post-reload report cut off before qmu_errors gave HEALTH-GATE PASS
        out, err, sent = self.run_reload(b"ok envelope=review reloads=2 handshake_gen=3",
                                         [self.ok(self.NEW), self.ok(self.PREV)])
        self.assert_rolled_back(out, err, sent, "post-reload health check failed")
        self.assertFalse(any(o.startswith("HEALTH-GATE PASS") for o in out), out)

    def test_s2_unterminated_rollback_ack_fails(self):
        # (b): a bare "ok" cut off by EOF printed "rolled back to ..."
        out, err, sent = self.run_reload((report(reloads=2, gen=3, errs=1) + "\n").encode(), [self.ok(self.NEW), b"ok"])
        self.assertIsInstance(err, self.Q.QdevError)
        self.assertIn(f"rollback to {self.PREV} FAILED", str(err))
        self.assertEqual(sent, [f"reload {self.NEW}{self.FLAGS}", f"reload {self.PREV}{self.FLAGS}"])

    def test_s3_complete_report_without_qmu_errors_rolls_back(self):
        # (c): a REQUIRED health field missing is an ambiguous report, a failed health check (not a 0)
        rep1 = " ".join(t for t in report(reloads=2, gen=3).split() if not t.startswith("qmu_errors="))
        out, err, sent = self.run_reload((rep1 + "\n").encode(), [self.ok(self.NEW), self.ok(self.PREV)])
        self.assert_rolled_back(out, err, sent, "qmu_errors")

    def test_s4_reload_reply_cut_off_rolls_back(self):
        # the reload's own reply cut off before its newline: it may have run, so it is rolled back
        out, err, sent = self.run_reload((report(reloads=2, gen=3) + "\n").encode(),
                                         [f"ok reloaded {self.NEW}".encode(), self.ok(self.PREV)])
        self.assert_rolled_back(out, err, sent, "no reply to the reload")

    def test_s5_complete_exchange_passes(self):
        out, err, sent = self.run_reload((report(reloads=2, gen=3) + "\n").encode(), [self.ok(self.NEW)])
        self.assertIsNone(err, err)
        self.assertTrue(any(o.startswith("HEALTH-GATE PASS") for o in out), out)
        self.assertEqual(sent, [f"reload {self.NEW}{self.FLAGS}"])

    BUSY = b"err reload: Device or resource busy\n"

    def test_s6_report_after_a_plugin_refusal_cut_off_rolls_back(self):
        # the report after "err reload: ..." cut off before its newline: unknown state -> the rollback
        out, err, sent = self.run_reload(b"ok envelope=pvg-envelope-1 reloads=1 handshake_gen=2",
                                         [self.BUSY, self.ok(self.PREV)])
        self.assertIsNone(err, err)
        self.assertEqual(sent, [f"reload {self.NEW}{self.FLAGS}", f"reload {self.PREV}{self.FLAGS}"])

    def test_s7_plugin_refusal_device_unchanged_no_rollback(self):
        # (a) over the real client and the real socket identity: the same process, PREV, available, reloads equal
        out, err, sent = self.run_reload((report(path=self.PREV) + "\n").encode(), [self.BUSY, self.ok(self.PREV)])
        self.assertIsInstance(err, self.Q.QdevError)
        self.assertIn("no rollback", str(err))
        self.assertEqual(sent, [f"reload {self.NEW}{self.FLAGS}"])

    def test_s8_report_from_another_process_rolls_back(self):
        # the reload's reply comes from a socket that replaced the first one at the same path (a restarted
        # process): the report after it, though it shows PREV unchanged, is another device instance's -> rollback
        out, err, sent = self.run_reload((report(path=self.PREV) + "\n").encode(), [self.BUSY, self.ok(self.PREV)],
                                         rebind_on=("reload",))
        self.assertIsNone(err, err)
        self.assertEqual(sent, [f"reload {self.NEW}{self.FLAGS}", f"reload {self.PREV}{self.FLAGS}"])

    def test_s9_encoded_path_over_the_socket(self):
        # D-L165-PATH-QUOTE over the production client: an encoded path= read from the socket, a failed health
        # gate, the rollback sent with the decoded file and acknowledged for it
        prev = "/opt/a%b/libmlapi.so"
        peer = Peer(self.path, {"abi": [self.ABI],
                                "backend": [(report(path=enc(prev)) + "\n").encode(),
                                            (report(reloads=2, gen=3, errs=1) + "\n").encode()],
                                "reload": [self.ok(self.NEW), self.ok(prev)]})
        self.addCleanup(peer.close)
        out = self.Q.device_reload(self.path, self.NEW, reset=True, allow_unflushed=True)
        self.assertEqual([line for line in peer.lines if line.startswith("reload ")],
                         [f"reload {self.NEW}{self.FLAGS}", f"reload {prev}{self.FLAGS}"])
        self.assertTrue(any(o.startswith(f"rolled back to {prev}") for o in out), out)

    RAW = "/opt/Previous Build/libmlapi.so"   # a path with a raw space: never the producer's form (option E)

    def test_s10_raw_space_before_the_reload_sends_no_reload(self):
        # PATH-QUOTE r2 (finding 1, the auditor's scripted-socket probe): the pre-reload report's path= holds a raw
        # space.  It is malformed, so nothing is sent: before, the reload went out and a failed health gate sent
        # "reload /opt/Previous" with the original flags
        peer = Peer(self.path, {"abi": [self.ABI], "backend": [(report(path=self.RAW) + "\n").encode()],
                                "reload": [self.ok(self.NEW), self.ok("/opt/Previous")]})
        self.addCleanup(peer.close)
        with self.assertRaises(self.Q.QdevError):
            self.Q.device_reload(self.path, self.NEW, reset=True, allow_unflushed=True)
        self.assertEqual([line for line in peer.lines if line.startswith("reload ")], [])

    def test_s11_raw_space_after_a_plugin_refusal_rolls_back(self):
        # PATH-QUOTE r2 (finding 1): the saved rollback target is a valid /opt/Previous; after the plugin's refusal
        # the report's path= holds the raw longer path.  It is no proof that /opt/Previous serves (PIN-0): rolled back
        prev = "/opt/Previous"
        peer = Peer(self.path, {"abi": [self.ABI],
                                "backend": [(report(path=prev) + "\n").encode(), (report(path=self.RAW) + "\n").encode()],
                                "reload": [self.BUSY, self.ok(prev)]})
        self.addCleanup(peer.close)
        self.Q.device_reload(self.path, self.NEW, reset=True, allow_unflushed=True)
        self.assertEqual([line for line in peer.lines if line.startswith("reload ")],
                         [f"reload {self.NEW}{self.FLAGS}", f"reload {prev}{self.FLAGS}"])

    def test_s13_token_like_raw_space_before_the_reload_sends_no_reload(self):
        # PATH-QUOTE r3 (audit REWORK 20261220T074955Z): the auditor's fixtures over the production client - the
        # pre-reload report's path= is "/opt/Previous" followed by a raw space and a word that looks like a field
        # (one a duplicate of the real irq_msi_disabled_raises): malformed, so nothing is sent
        for raw in ParseTest.RAW_TOKEN_LIKE[:2]:
            with self.subTest(raw=raw):
                path = os.path.join(tempfile.mkdtemp(dir=self.dir), "control.sock")
                peer = Peer(path, {"abi": [self.ABI], "backend": [(report(path=raw) + "\n").encode()],
                                   "reload": [self.ok(self.NEW), self.ok("/opt/Previous")]})
                self.addCleanup(peer.close)
                with self.assertRaises(self.Q.QdevError):
                    self.Q.device_reload(path, self.NEW, reset=True, allow_unflushed=True)
                self.assertEqual([line for line in peer.lines if line.startswith("reload ")], [])

    def test_s14_token_like_raw_space_after_a_plugin_refusal_rolls_back(self):
        # PATH-QUOTE r3: the saved target is a valid /opt/Previous; after the plugin's refusal the report's path= is
        # "/opt/Previous b=1" or "/opt/Previous irq_msi_disabled_raises=5" written raw.  It is no proof that
        # /opt/Previous serves (PIN-0): rolled back to the saved target.  Positive control: the same report with
        # the ordinary /opt/Previous proves it (no rollback, S-7's rule)
        prev = "/opt/Previous"
        for raw in ParseTest.RAW_TOKEN_LIKE[:2] + (prev,):
            with self.subTest(raw=raw):
                path = os.path.join(tempfile.mkdtemp(dir=self.dir), "control.sock")
                peer = Peer(path, {"abi": [self.ABI],
                                   "backend": [(report(path=prev) + "\n").encode(),
                                               (report(path=raw) + "\n").encode()],
                                   "reload": [self.BUSY, self.ok(prev)]})
                self.addCleanup(peer.close)
                try:
                    err = None
                    self.Q.device_reload(path, self.NEW, reset=True, allow_unflushed=True)
                except self.Q.QdevError as e:
                    err = e
                sent = [line for line in peer.lines if line.startswith("reload ")]
                if raw == prev:
                    self.assertIn("no rollback", str(err))
                    self.assertEqual(sent, [f"reload {self.NEW}{self.FLAGS}"])
                else:
                    self.assertIsNone(err, err)
                    self.assertEqual(sent, [f"reload {self.NEW}{self.FLAGS}", f"reload {prev}{self.FLAGS}"])

    def test_s12_unsuffixed_ack_of_a_path_ending_in_nbsp(self):
        # PATH-QUOTE r2 (finding 2): a sendable rollback target ending in U+00A0 (literal in the report; qdev-host's
        # reload verb takes its UTF-8 bytes as part of the argument); a no-reset reload, so the success reply ends
        # right after the path (qdev-host reload_reply: no " (reset)", no note).  The acknowledgement is that exact
        # path: rolled back
        prev = "/opt/libmlapi.so\u00a0"
        peer = Peer(self.path, {"abi": [self.ABI],
                                "backend": [(report(path=enc(prev)) + "\n").encode(),
                                            (report(reloads=2, gen=3, errs=1) + "\n").encode()],
                                "reload": [f"ok reloaded {self.NEW}\n".encode(), f"ok reloaded {prev}\n".encode()]})
        self.addCleanup(peer.close)
        out = self.Q.device_reload(self.path, self.NEW, reset=False, allow_unflushed=True)
        self.assertEqual([line for line in peer.lines if line.startswith("reload ")],
                         [f"reload {self.NEW} --allow-unflushed", f"reload {prev} --allow-unflushed"])
        self.assertTrue(any(o.startswith(f"rolled back to {prev}") for o in out), out)


if __name__ == "__main__":
    unittest.main(verbosity=2)
