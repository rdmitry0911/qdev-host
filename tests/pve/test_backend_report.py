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


class ParseTest(unittest.TestCase):
    def setUp(self):
        self.Q = load()

    def test_p1_layout(self):
        r = self.Q._parse_backend_report(report(reloads=4, gen=7, errs=3, gpur=1))
        self.assertEqual((r["reloads"], r["handshake_gen"], r["qmu_errors"], r["gpu_restarts"]), ("4", "7", "3", "1"))
        self.assertEqual(r["path"], "/opt/uvg/qmetal/libmlapi.so")
        # the banner reader is unchanged (diagnostic only: "backend now: ..."); it keeps the later quoted values
        self.assertTrue(r["banner"].startswith("libmlapi test'"), r["banner"])

    def test_p2_path_words_are_not_fields(self):
        # a recorded library path with spaces: its words are not structured fields
        r = self.Q._parse_backend_report(report(errs=3, gen=2, path="/x/a qmu_errors=0 handshake_gen=9 b/libmlapi.so"))
        self.assertEqual((r["qmu_errors"], r["handshake_gen"]), ("3", "2"))
        self.assertEqual(r["path"], "/x/a")   # the unquoted field holds no space: its first word, as before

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

    def reload(self, rep1, reload=None, abi=None, rep0=None):
        """device_reload NEW with FLAGS; (its progress lines or None, the exception it raised or None)"""
        self.script = {"abi": abi or ["ok envelope-1 test-plugin 0.1"],
                       "backend": [rep0 or report(reloads=1, gen=2, errs=0, path=self.PREV), rep1],
                       "reload": reload or [f"ok reloaded {self.NEW} (reset)", f"ok reloaded {self.PREV} (reset)"]}
        try:
            return self.Q.device_reload("/ctl", self.NEW, reset=True, allow_unflushed=True), None
        except Exception as e:   # noqa: BLE001 - which exception escaped is part of the result
            return None, e

    def reloads(self):
        return [s for s in self.sent if s.startswith("reload ")]

    def assert_rolled_back(self, out, err, why):
        self.assertIsNone(err, f"device_reload raised instead of rolling back: {err}")
        self.assertEqual(self.reloads(), [f"reload {self.NEW}{self.FLAGS}", f"reload {self.PREV}{self.FLAGS}"])
        self.assertTrue(any("HEALTH-GATE FAIL" in o and why in o for o in out), out)

    def test_g1_new_error_behind_a_path_word_rolls_back(self):
        # after the reload the backend reports one new QMU error; a word of its path reads qmu_errors=0
        out, err = self.reload(report(reloads=2, gen=3, errs=1, path="/x/b qmu_errors=0 c/libmlapi.so"))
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

    def test_g15_failed_reload_rolls_back(self):
        # the plugin's reload ran and failed (qdev-host.c 2663), or ran with the VM left paused (2695): rollback
        for reply in ("err reload: Input/output error (device unavailable: session_create failed)",
                      "err reload: backend reloaded, but the guest's vCPUs could not be continued over QMP (x): "
                      "VM left paused"):
            with self.subTest(reply=reply):
                self.sent = []
                out, err = self.reload(report(reloads=2, gen=3), reload=[reply, f"ok reloaded {self.PREV}"])
                self.assertIsNone(err, err)
                self.assertEqual(self.reloads(), [f"reload {self.NEW}{self.FLAGS}", f"reload {self.PREV}{self.FLAGS}"])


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


if __name__ == "__main__":
    unittest.main(verbosity=2)
