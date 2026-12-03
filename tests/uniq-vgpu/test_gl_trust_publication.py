#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Exercise the production trust writer's publication boundaries.

The EIO is a directory-fsync double; the competing writers use real flock,
rename and filesystem aliases in a temporary directory.  No GPU is involved.
"""
import contextlib
import errno
import importlib.machinery
import importlib.util
import io
import multiprocessing
import os
import secrets
import stat
import sys
import tempfile
import unittest
from unittest import mock

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
BIN = os.environ.get("UNIQVGPU_BIN_DIR") or os.path.abspath(os.path.join(HERE, "..", "..", "bin"))
TOOL = os.path.join(BIN, "uniq-vgpu-gl-trust")
loader = importlib.machinery.SourceFileLoader("gl_trust_under_test", TOOL)
spec = importlib.util.spec_from_loader(loader.name, loader)
gl_trust = importlib.util.module_from_spec(spec)
loader.exec_module(gl_trust)


def writer(path, suffix, ready, entered, release, result):
    try:
        ready.set()

        def compute():
            with open(path, "rb") as f:
                before = f.read()
            entered.set()
            if release is not None and not release.wait(5):
                raise RuntimeError("test release timed out")
            return before + suffix

        gl_trust.publish(path, compute)
        result.put(None)
    except Exception as e:
        result.put(repr(e))


class PublicationTest(unittest.TestCase):
    def test_file_fsync_failure_keeps_predecessor_and_cleans_owned_temp(self):
        with tempfile.TemporaryDirectory() as td:
            out = os.path.join(td, "trust.txt")
            with open(out, "wb") as f:
                f.write(b"old\n")
            with mock.patch.object(gl_trust.os, "fsync", side_effect=OSError(errno.EIO, "test file fsync")):
                with self.assertRaises(gl_trust.TrustError):
                    gl_trust.publish(out, lambda: b"new\n")
            with open(out, "rb") as f:
                self.assertEqual(f.read(), b"old\n")
            self.assertEqual(sorted(os.listdir(td)), [".trust.txt.lock", "trust.txt"])

    def test_existing_temporary_name_is_never_removed_or_written(self):
        with tempfile.TemporaryDirectory() as td:
            out = os.path.join(td, "trust.txt")
            victim = os.path.join(td, "victim")
            planted = os.path.join(td, ".trust.txt.collision.new")
            with open(victim, "wb") as f:
                f.write(b"protected\n")
            os.symlink(victim, planted)
            with mock.patch.object(secrets, "token_hex", side_effect=["collision", "owned"]):
                gl_trust.publish(out, lambda: b"new\n")
            self.assertTrue(os.path.islink(planted))
            with open(victim, "rb") as f:
                self.assertEqual(f.read(), b"protected\n")
            with open(out, "rb") as f:
                self.assertEqual(f.read(), b"new\n")
            self.assertFalse(os.path.exists(os.path.join(td, ".trust.txt.owned.new")))

    def test_directory_fsync_failure_reports_visible_uncertain_update(self):
        with tempfile.TemporaryDirectory() as td:
            out = os.path.join(td, "trust.txt")
            previous = b"1" * 40 + b" gl\n"
            successor = b"2" * 40 + b" gl\n"
            keep = os.path.join(td, "keep.txt")
            with open(out, "wb") as f:
                f.write(previous)
            with open(keep, "wb") as f:
                f.write(successor)
            real_fsync = os.fsync

            def failing_directory_fsync(fd):
                if stat.S_ISDIR(os.fstat(fd).st_mode):
                    raise OSError(errno.EIO, "test directory fsync")
                return real_fsync(fd)

            error = io.StringIO()
            with open(out, "rb") as held, mock.patch.object(gl_trust.os, "fsync", failing_directory_fsync), \
                    mock.patch.object(sys, "argv", [TOOL, out, "--keep", keep]), \
                    contextlib.redirect_stderr(error), contextlib.redirect_stdout(io.StringIO()):
                rc = gl_trust.main()
                held_bytes = held.read()
            with open(out, "rb") as fresh:
                published = fresh.read()
            self.assertEqual(held_bytes, previous)
            self.assertIn(successor, published)
            self.assertEqual(rc, 2, error.getvalue())
            self.assertIn("published", error.getvalue().lower())
            self.assertIn("durability", error.getvalue().lower())

    def test_parent_symlink_dotdot_aliases_share_the_lock(self):
        ctx = multiprocessing.get_context("fork")
        with tempfile.TemporaryDirectory() as td:
            real = os.path.join(td, "real")
            os.makedirs(os.path.join(real, "child"))
            os.symlink(os.path.join(real, "child"), os.path.join(td, "alias"))
            direct = os.path.join(real, "trust.txt")
            alias = os.path.join(td, "alias", "..", "trust.txt")
            with open(direct, "wb") as f:
                f.write(b"old\n")
            self.assertTrue(os.path.samefile(direct, alias))
            first_ready, first_entered, release = (ctx.Event() for _ in range(3))
            second_ready, second_entered = ctx.Event(), ctx.Event()
            result = ctx.Queue()
            first = ctx.Process(target=writer, args=(alias, b"first\n", first_ready, first_entered, release, result))
            second = ctx.Process(target=writer, args=(direct, b"second\n", second_ready, second_entered, None, result))
            first.start()
            try:
                self.assertTrue(first_ready.wait(3))
                self.assertTrue(first_entered.wait(3))
                second.start()
                self.assertTrue(second_ready.wait(3))
                entered_while_first_held = second_entered.wait(0.5)
            finally:
                release.set()
                for process in (first, second):
                    if process.pid is not None:
                        process.join(6)
                        if process.is_alive():
                            process.terminate()
                            process.join()
            self.assertEqual(first.exitcode, 0)
            self.assertEqual(second.exitcode, 0)
            self.assertIsNone(result.get(timeout=1))
            self.assertIsNone(result.get(timeout=1))
            self.assertFalse(entered_while_first_held, "both spellings entered the read/merge section together")
            with open(direct, "rb") as f:
                self.assertEqual(f.read(), b"old\nfirst\nsecond\n")


if __name__ == "__main__":
    unittest.main(verbosity=2)
