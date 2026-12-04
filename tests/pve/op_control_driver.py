#!/usr/bin/env python3
"""Schedule the production PVE client against a scoped Unix control-process double."""
import multiprocessing as mp
import os
import socket
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, os.path.abspath("pve"))
import qdev_pve as q

scenario = sys.argv[1]
attached = "ok attached card7:DP-1 64x48@60 exact copy"
degraded = ("ok detached-degraded card7:DP-1 restore refused: cursor=0 crtc=EACCES dpms=EIO "
            "(master dropped, the card is free)")

def line(sock):
    data = b""
    while b"\n" not in data:
        part = sock.recv(4096)
        if not part:
            return ""
        data += part
    return data.decode().split("\n", 1)[0]

def reply(sock, text):
    sock.sendall((text + "\n").encode())

def replacement(path, ready, done, result, old_client_fd, old_listener_fd):
    os.close(old_client_fd)
    os.close(old_listener_fd)
    os.unlink(path)
    listener = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    listener.bind(path)
    listener.listen(1)
    listener.settimeout(8)
    ready.set()
    try:
        c, _ = listener.accept(); c.settimeout(8)
        data = c.recv(4096)
        received = len(data)
        if scenario == "preflight_swap" and data:
            if data.decode().strip() == "kms op reserve":
                reply(c, "ok op 1")
                request = line(c)
                received += len(request) + 1
            reply(c, attached)
        elif scenario == "legacy_swap" and data:
            reply(c, attached)
        result.send("REPLACEMENT_BYTES " + str(received))
        c.close()
        done.wait(8)
    except Exception as exc:
        result.send("SERVER_ERROR replacement " + type(exc).__name__ + ":" + str(exc))
    finally:
        listener.close()

def server(path, ready, done, result, switch_ready):
    calls = []
    listener = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    listener.bind(path)
    listener.listen(4)
    listener.settimeout(8)
    ready.set()
    try:
        c, _ = listener.accept()
        c.settimeout(8)
        request = line(c)
        if not request and scenario.startswith("no_pidfd"):
            c.close()
            c, _ = listener.accept(); c.settimeout(8)
            request = line(c)
        calls.append(request)
        if scenario == "legacy_dead_after_reply" and request == "kms status":
            reply(c, "ok detached gen=0 attaches=0 detaches=0")
            c.close()
            c, _ = listener.accept(); c.settimeout(8)
            request = line(c); calls.append(request)
            if request != "kms op reserve":
                raise RuntimeError("expected a capability probe")
            reply(c, "err usage: kms attach ... | kms detach ...")
            c.close()
            c, _ = listener.accept(); c.settimeout(8)
            request = line(c); calls.append(request)
            reply(c, attached)
            c.close()
            result.send("CALLS " + ",".join(calls))
            return
        if scenario == "legacy_swap" and request == "kms status":
            reply(c, "ok detached gen=0 attaches=0 detaches=0")
            c.close()
            c, _ = listener.accept(); c.settimeout(8)
            request = line(c); calls.append(request)
            if request != "kms op reserve":
                raise RuntimeError("expected a capability probe")
            replacement_receive, replacement_send = mp.Pipe(duplex=False)
            other = mp.Process(target=replacement, args=(path, switch_ready, done, replacement_send,
                                                         c.fileno(), listener.fileno()))
            other.start()
            if not switch_ready.wait(3):
                raise RuntimeError("replacement did not listen")
            reply(c, "err usage: kms attach ... | kms detach ...")
            c.close()
            result.send("CALLS " + ",".join(calls))
            if replacement_receive.poll(5):
                result.send(replacement_receive.recv())
            done.wait(8)
            other.join(3)
            if other.is_alive():
                other.terminate(); other.join(3)
            return
        if scenario == "preflight_swap" and request == "kms status":
            replacement_receive, replacement_send = mp.Pipe(duplex=False)
            other = mp.Process(target=replacement, args=(path, switch_ready, done, replacement_send,
                                                         c.fileno(), listener.fileno()))
            other.start()
            if not switch_ready.wait(3):
                raise RuntimeError("replacement did not listen")
            reply(c, "ok detached gen=0 attaches=0 detaches=0")
            c.close()
            result.send("CALLS " + ",".join(calls))
            if replacement_receive.poll(5):
                result.send(replacement_receive.recv())
            done.wait(8)
            other.join(3)
            if other.is_alive():
                other.terminate(); other.join(3)
            return
        if request == "kms op reserve":
            if scenario.startswith("legacy"):
                reply(c, "err usage: kms attach ... | kms detach ...")
                c.close()
                c, _ = listener.accept(); c.settimeout(8)
                request = line(c); calls.append(request)
            else:
                reply(c, "ok op 0" if scenario == "bad_ticket" else "ok op 1")
                if scenario == "bad_ticket":
                    c.close()
                    result.send("CALLS " + ",".join(calls))
                    done.wait(8)
                    return
                request = line(c); calls.append(request)
        if scenario == "different_peer" and any("op=1" in call for call in calls):
            replacement_ready = mp.Event()
            replacement_receive, replacement_send = mp.Pipe(duplex=False)
            other = mp.Process(target=replacement, args=(path, replacement_ready, done, replacement_send,
                                                         c.fileno(), listener.fileno()))
            other.start()
            if not replacement_ready.wait(3):
                raise RuntimeError("replacement did not listen")
            c.close()
            result.send("CALLS " + ",".join(calls))
            if replacement_receive.poll(5):
                result.send(replacement_receive.recv())
            done.wait(8)
            other.join(3)
            if other.is_alive():
                other.terminate(); other.join(3)
            return
        if scenario == "reply_malformed":
            # The mutation completed, but its direct reply was truncated to a
            # complete, syntactically invalid line. The retained result is exact.
            reply(c, "ok")
            c.close()
            listener.settimeout(1)
            try:
                c, _ = listener.accept(); c.settimeout(8)
                request = line(c); calls.append(request)
                reply(c, "ok op result " + attached)
                c.close()
            except socket.timeout:
                pass
        elif scenario in ("done", "degraded", "cancel", "overwritten", "replaced", "legacy_lost", "no_pidfd_lost", "malformed"):
            c.close()                   # the mutation reply is lost
            if scenario == "replaced":
                result.send("CALLS " + ",".join(calls))
                listener.close()
                return                   # process exit makes the retained peer pidfd readable
            if scenario not in ("legacy_lost",) and any("op=1" in call for call in calls):
                c, _ = listener.accept(); c.settimeout(8)
                request = line(c); calls.append(request)
                if scenario == "done":
                    reply(c, "ok op result " + attached)
                elif scenario == "degraded":
                    reply(c, "ok op result " + degraded)
                elif scenario == "cancel":
                    reply(c, "ok op cancelled")
                elif scenario == "malformed":
                    reply(c, "ok op result ok attached card7:DP-1")
                else:
                    reply(c, "err op unknown")
                c.close()
        else:
            reply(c, attached)
            c.close()
        result.send("CALLS " + ",".join(calls))
        if scenario == "dead_after_reply":
            return                     # reply queued, then this exact peer exits
        done.wait(8)                     # keep the original peer alive until client qualification completes
    except Exception as exc:
        result.send("SERVER_ERROR " + type(exc).__name__ + ":" + str(exc))
    finally:
        listener.close()

with tempfile.TemporaryDirectory(prefix="w7h-op-", dir="/tmp") as temp:
    path = str(Path(temp) / "sock")
    ready, done, switch_ready = mp.Event(), mp.Event(), mp.Event()
    receive, send = mp.Pipe(duplex=False)
    proc = mp.Process(target=server, args=(path, ready, done, send, switch_ready))
    proc.start()
    if not ready.wait(3):
        print("RESULT setup-failed", flush=True)
        proc.terminate(); proc.join(3)
        sys.exit(2)
    try:
        if scenario.startswith("no_pidfd"):
            q._SO_PEERPIDFD = 2147483647   # local test boundary: the kernel refuses this option
        if scenario in ("dead_after_reply", "legacy_dead_after_reply"):
            original_line = q._socket_line
            def read_after_peer_exit(sock, request):
                response = original_line(sock, request)
                if " op=" in request or (scenario == "legacy_dead_after_reply" and "kms attach " in request):
                    proc.join(3)
                    if proc.is_alive():
                        raise RuntimeError("peer did not exit after its reply")
                return response
            q._socket_line = read_after_peer_exit
        if scenario in ("preflight_swap", "legacy_swap", "legacy_dead_after_reply"):
            if hasattr(q, "_admit_status"):
                with q._admit_status(path, "kms") as (status, peer):
                    if scenario == "preflight_swap" and not switch_ready.wait(3):
                        raise RuntimeError("replacement not ready")
                    answer = q.display_attach(path, "/dev/dri/card7:DP-1", prefix="kms", gen=status["gen"], _peer=peer)
            else:
                status = q.display_status(path, prefix="kms")
                if scenario == "preflight_swap" and not switch_ready.wait(3):
                    raise RuntimeError("replacement not ready")
                answer = q.display_attach(path, "/dev/dri/card7:DP-1", prefix="kms", gen=status["gen"])
        elif scenario == "degraded":
            answer = q.display_detach(path, prefix="kms", gen=1, expected_spec="/dev/dri/card7:DP-1")
        else:
            answer = q.display_attach(path, "/dev/dri/card7:DP-1", prefix="kms", gen=0)
        print("RESULT ok " + answer)
    except q.KmsUnknown as exc:
        print("RESULT unknown " + str(exc))
    except q.QdevError as exc:
        print("RESULT refused " + str(exc))
    finally:
        done.set()
    if receive.poll(3):
        print(receive.recv())
    proc.join(3)
    if scenario in ("different_peer", "preflight_swap", "legacy_swap") and receive.poll(1):
        print(receive.recv())
    if proc.is_alive():
        proc.terminate(); proc.join(3)
        print("SERVER_ERROR did-not-exit")
