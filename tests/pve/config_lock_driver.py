#!/usr/bin/env python3
"""Schedule two production PVE writers; assertions live in the native harness."""
import os
import sys
import tempfile
import threading
import subprocess
import errno
import select
import importlib.machinery
import importlib.util
from contextlib import redirect_stdout
from io import StringIO
from pathlib import Path
from types import SimpleNamespace

sys.path.insert(0, os.path.abspath("pve"))
import qdev_pve as q
import config_lock_trace as lock_trace

scenario = sys.argv[1]
spec = "/dev/dri/card7:DP-1"
if scenario == "update_worker":
    q.CONF_DIR = Path(sys.argv[2])
    q.plugin_fields = lambda _: {"kms": True, "display": True, "persistent": True}
    q.validate_device = lambda *a: None
    q.needs_shared_memory = lambda *a: False
    q.vm_running = lambda *a: False
    q.process_active = lambda *a: False
    q.write_unit_env = lambda *a: None
    notify_fd = int(sys.argv[3])
    lock_trace.trace_flock(lambda status: os.write(notify_fd, b"B" if status == "blocked" else b"U"), lambda: True)
    q.update_device(145, "pvg0", args="new")
    os.close(notify_fd)
    print("WORKER ok")
    sys.exit(0)
with tempfile.TemporaryDirectory(prefix="pve-config-writers-") as temp:
    q.CONF_DIR = Path(temp)
    q.UNIT_DIR = Path(temp)
    if scenario == "guards":
        if not hasattr(q, "config_locks"):
            print("OBS guards=unavailable")
            sys.exit(0)
        nested_exception = False
        try:
            with q.config_locks(145):
                with q.config_locks(145):
                    raise ValueError("test exception")
        except ValueError:
            nested_exception = True
        finished = []
        barrier = threading.Barrier(2)
        def lock_pair(first, second):
            barrier.wait(timeout=2)
            with q.config_locks(first, second):
                finished.append(True)
        workers = [threading.Thread(target=lock_pair, args=pair, daemon=True)
                   for pair in ((145, 103), (103, 145))]
        for worker in workers:
            worker.start()
        for worker in workers:
            worker.join(3)
        original_flock = q.fcntl.flock
        def fail_second(fd, operation):
            if os.readlink(f"/proc/self/fd/{fd}").endswith("/.145.lock"):
                raise OSError(errno.EIO, "scoped second lock refusal")
            return original_flock(fd, operation)
        q.fcntl.flock = fail_second
        refused = False
        try:
            with q.config_locks(103, 145):
                pass
        except q.QdevError:
            refused = True
        finally:
            q.fcntl.flock = original_flock
        released = threading.Event()
        def after_failure():
            with q.config_locks(103):
                released.set()
        retry = threading.Thread(target=after_failure, daemon=True)
        retry.start()
        retry.join(3)
        print("OBS nested_exception=" + str(nested_exception))
        print("OBS pair_finished=" + str(len(finished)))
        print("OBS pair_alive=" + str(sum(w.is_alive() for w in workers)))
        print("OBS second_refused=" + str(refused))
        print("OBS first_released=" + str(released.is_set()))
        sys.exit(0)
    q.save_conf({"vmid": 145, "port_addr": "0x08", "previous_hookscript": None,
                 "devices": [{"id": "pvg0", "plugin": "mock", "args": "old", "bus": "pcie.0",
                              "display": False, "kms": None, "persistent": False, "extra": []}]})
    q.plugin_fields = lambda _: {"kms": True, "display": True, "persistent": True}
    q.display_attach = lambda *a, **k: "ok attached card7:DP-1 64x48@60 exact copy"
    q.device_control = lambda *a: "scoped-device-double"
    q.validate_device = lambda *a: None
    q.needs_shared_memory = lambda *a: False
    q.vm_running = lambda *a: False
    q.process_active = lambda *a: False
    q.write_unit_env = lambda *a: None
    q.check_editable = lambda *a: None
    q.vm_config = lambda *a: {}
    q.detach = lambda *a: "detached"
    q.restore_hookscript = lambda *a: None
    q.is_pcie_machine = lambda *a: True
    q.snippets_dir = lambda *a: None
    q.ensure_hookscript = lambda *a: None
    q.vm_node = lambda *a: None
    q.live_reboot_policy = lambda *a: None
    q.run = lambda *a, **k: SimpleNamespace(returncode=0, stdout="", stderr="")

    orig_load = q.load_conf
    ready, writer_started, writer_done, progress = (threading.Event() for _ in range(4))
    result = {"attach": "not-run", "writer": "not-run", "writer_completed_during_read": False,
              "writer_lock": "none"}
    attach_reads = 0

    def report_lock(status):
        result["writer_lock"] = status
        progress.set()

    lock_trace.trace_flock(report_lock, lambda: threading.current_thread().name == "writer")

    def observed_load(vmid):
        global attach_reads
        conf = orig_load(vmid)
        if threading.current_thread().name == "attach":
            attach_reads += 1
            if attach_reads == 2:  # _persist_kms has captured the real file, before it edits and saves it
                ready.set()
                if not writer_started.wait(3):
                    raise RuntimeError("writer did not start")
                if not progress.wait(5):
                    raise RuntimeError("writer neither reached the lock nor completed")
                result["writer_completed_during_read"] = writer_done.is_set()
        return conf

    q.load_conf = observed_load

    def attach():
        try:
            q.display_attach_vm(145, "pvg0", spec)
            result["attach"] = "ok"
        except Exception as exc:
            result["attach"] = type(exc).__name__ + ":" + str(exc)

    def writer():
        writer_started.set()
        try:
            if scenario == "update":
                q.update_device(145, "pvg0", args="new")
            elif scenario == "process":
                read_fd, write_fd = os.pipe()
                child = subprocess.Popen([sys.executable, __file__, "update_worker", temp, str(write_fd)],
                                         stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                                         pass_fds=(write_fd,))
                os.close(write_fd)
                if not select.select([read_fd], [], [], 5)[0]:
                    child.kill()
                    child.communicate()
                    os.close(read_fd)
                    raise RuntimeError("child lock observation timed out")
                signal = os.read(read_fd, 1)
                os.close(read_fd)
                if signal:
                    report_lock("blocked" if signal == b"B" else "free")
                try:
                    stdout, stderr = child.communicate(timeout=5)
                except subprocess.TimeoutExpired:
                    child.kill()
                    child.communicate()
                    raise
                if child.returncode or "WORKER ok" not in stdout:
                    raise RuntimeError("worker failed: " + stderr)
            elif scenario == "remove":
                q.remove_device(145, "pvg0")
            elif scenario == "add":
                q.add_device(145, "extra", "mock", bus="pcie.0")
            elif scenario == "policy":
                q.set_reboot_policy(145, "reset")
            elif scenario == "tb":
                import qdev_tb as tb
                tb.write_files = lambda *a: None
                tb.ensure_args = lambda *a: False
                loader = importlib.machinery.SourceFileLoader("qdevctl_test", "pve/qdevctl")
                module_spec = importlib.util.spec_from_loader(loader.name, loader)
                ctl = importlib.util.module_from_spec(module_spec)
                loader.exec_module(ctl)
                args = SimpleNamespace(vmid=145, io_reserve=None, mem_reserve=None, pref64_reserve=None,
                                       ports=4, acpi=None, hotplug=None, power_controller=None)
                with redirect_stdout(StringIO()):
                    ctl.cmd_tb(args)
            else:
                raise RuntimeError("unknown scenario")
            result["writer"] = "ok"
        except Exception as exc:
            result["writer"] = type(exc).__name__ + ":" + str(exc)
        finally:
            writer_done.set()
            progress.set()

    a = threading.Thread(target=attach, name="attach", daemon=True)
    a.start()
    if not ready.wait(3):
        print("SCHEDULER attach did not reach persistence", flush=True)
        sys.exit(2)
    b = threading.Thread(target=writer, name="writer", daemon=True)
    b.start()
    a.join(5)
    b.join(5)
    if a.is_alive() or b.is_alive():
        print("SCHEDULER writer did not finish", flush=True)
        sys.exit(2)
    conf = orig_load(145)
    dev = q.find_device(conf, "pvg0")
    print("RESULT attach=" + result["attach"] + " writer=" + result["writer"])
    print("ORDER writer_completed_during_read=" + str(result["writer_completed_during_read"]))
    print("LOCK writer=" + result["writer_lock"])
    print("OBS device=" + ("present" if dev else "absent"))
    print("OBS args=" + str(dev.get("args") if dev else None))
    print("OBS kms=" + str(dev.get("kms") if dev else None))
    print("OBS extra=" + ("present" if q.find_device(conf, "extra") else "absent"))
    print("OBS policy=" + str(conf.get("reboot_policy")))
    print("OBS tb_ports=" + str(conf.get("tb", {}).get("ports")))
