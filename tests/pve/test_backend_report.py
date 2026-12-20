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
answers `abi`, `backend` (a scripted sequence of reports) and `reload` (recorded).  Not evidence for qdev-host or a
plugin; tools/test-reload-guard.sh covers the host's own reader.
"""
import importlib.machinery, importlib.util, os, sys, unittest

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


class HealthGateTest(unittest.TestCase):
    """device_reload's health gate (qmu_errors) against the scripted reports"""

    def setUp(self):
        self.Q = load()
        self.sent = []
        self.reports = []

        def control_cmd(path, line, timeout=5.0):
            self.sent.append(line)
            if line == "abi":
                return "ok envelope-1 test-plugin 0.1"
            if line == "backend":   # the scripted reports in order, the last one repeated
                return self.reports.pop(0) if len(self.reports) > 1 else self.reports[0]
            if line.startswith("reload "):
                return "ok reloaded " + line.split()[1] + " (reset)"
            return "err unknown"

        self.Q.control_cmd = control_cmd

    def test_g1_new_error_behind_a_path_word_rolls_back(self):
        # after the reload the backend reports one new QMU error; a word of its path reads qmu_errors=0
        self.reports = [report(reloads=1, gen=2, errs=0, path="/opt/a/libmlapi.so"),
                        report(reloads=2, gen=3, errs=1, path="/x/b qmu_errors=0 c/libmlapi.so")]
        out = self.Q.device_reload("/ctl", "/x/b/libmlapi.so", reset=True)
        self.assertTrue(any("HEALTH-GATE FAIL" in o and "new QMU [ERROR]" in o for o in out), out)
        self.assertIn("reload /opt/a/libmlapi.so --reset", self.sent)

    def test_g2_duplicate_field_before_the_reload_sends_no_reload(self):
        self.reports = [report(errs=1, extra=" qmu_errors=0")]
        with self.assertRaises(self.Q.QdevError):
            self.Q.device_reload("/ctl", "/x/b/libmlapi.so", reset=True)
        self.assertFalse(any(s.startswith("reload ") for s in self.sent), self.sent)

    def test_g3_clean_reload_passes(self):
        self.reports = [report(reloads=1, gen=2, errs=0), report(reloads=2, gen=3, errs=0)]
        out = self.Q.device_reload("/ctl", "/x/b/libmlapi.so", reset=True)
        self.assertTrue(any(o.startswith("HEALTH-GATE PASS") for o in out), out)
        self.assertEqual([s for s in self.sent if s.startswith("reload ")], ["reload /x/b/libmlapi.so --reset"])


if __name__ == "__main__":
    unittest.main(verbosity=2)
