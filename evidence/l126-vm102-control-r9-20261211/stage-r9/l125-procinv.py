#!/usr/bin/env python3
# l125-procinv.py - lane L125 (2026-12-09), read-only /proc inventory for l125-stand.sh (VM 102 HDMI display-1, G4 R2).
# Read-only: it reads /proc and runs "ss -xapn"; it writes nothing and signals nothing (R3: the lock holder and its
# pidfd release are gone; the operation itself holds the stand flock).  inventory and holders end with "END rc=N";
# the caller refuses an output without it.
#   ident PID            "BOOT PID STARTTIME": a non-recycled identity (boot id + pid + start time in clock ticks);
#                        rc 1 when the process is gone
#   inventory            every qdev-host process with its argv parsed exactly as qdev-host's getopt_long parses it,
#                        every listening control/display socket with its listener, every panel client in flight, every
#                        live process that could not be inspected
#   holders              every descriptor on /dev/dri/card2, a memfd or a dma-buf, with the holder's identity and the
#                        object's (dev, ino)
# Env: L125_PROC (default /proc), L125_ROOT (path prefix of the host's files; "" on the host, a fake tree in tests),
#      L125_CLIENT_SHAS (space-separated sha256 of every known panel client binary).
# rc: 0 complete; 2 some live process could not be inspected (the caller treats that as NOT KNOWN); 64 usage.
# G4 HOLD 223437Z findings 2 (identity), 5 (argv parsing, socket association) and 11 (holders of both classes).
import base64, hashlib, os, re, subprocess, sys

PROC = os.environ.get("L125_PROC", "/proc")
ROOT = os.environ.get("L125_ROOT", "")
CLIENT_SHAS = set(os.environ.get("L125_CLIENT_SHAS", "").split())
PF_KTHREAD = 0x00200000

# qdev-host main 46e7c37 qdev-host.c:4165-4180 (identical to 902af86; 4515083 lacks display-slot-p2p): getopt_long with
# optstring "p:s:a:P:B:N:V:D:f:K:Q:S:vh" and this table.  A key is the short letter or the long option's val.
SHORTOPTS = "p:s:a:P:B:N:V:D:f:K:Q:S:vh"
LONGOPTS = {
    "plugin": (1, "p"), "socket": (1, "s"), "plugin-args": (1, "a"), "display-p2p": (1, "P"),
    "display-bus": (1, "B"), "display-name": (1, "N"), "vm-name": (1, "V"), "dump-dir": (1, "D"), "fps": (1, "f"),
    "verbose": (0, "v"), "kms": (1, "K"), "on-connect": (1, 1), "on-disconnect": (1, 2), "qemu-display": (1, "Q"),
    "qemu-display-dest": (1, 3), "qemu-console": (1, 4), "stats-interval": (1, "S"), "idle-fps": (1, 5),
    "idle-after": (1, 6), "head-origin": (1, 7), "desktop": (1, 8), "kms-copy": (0, 9), "control": (1, 10),
    "qemu-qmp": (1, 11), "vm-qmp": (1, 12), "kms-standby": (0, 13), "panel-id": (1, 14),
    "display-slot-p2p": (1, 15), "help": (0, "h"),
}


class ParseError(Exception):
    pass


def gnu_getopt_long(argv, posixly_correct=False):
    """[(key, value)] in order, as glibc getopt_long returns them (permutation unless POSIXLY_CORRECT; '--' ends the
    options; a long option may be any unique prefix, '=value' or the next word; short options may be clustered and take
    the rest of the word or the next word).  Raises ParseError where getopt_long would return '?' or ':' - qdev-host
    then exits in usage(), so a running process with such an argv is not understood and the caller stops."""
    out, i = [], 1
    while i < len(argv):
        a = argv[i]
        if a == "--":
            break
        if not a.startswith("-") or a == "-":
            if posixly_correct:
                break
            i += 1
            continue
        if a.startswith("--"):
            name, eq, val = a[2:].partition("=")
            if name in LONGOPTS:
                cands = [name]
            else:
                cands = [n for n in LONGOPTS if n.startswith(name)]
            if not cands:
                raise ParseError("unrecognized option %r" % a)
            if len(cands) > 1 and len({LONGOPTS[c] for c in cands}) > 1:
                raise ParseError("ambiguous option %r (%s)" % (a, ",".join(sorted(cands))))
            has, key = LONGOPTS[cands[0]]
            if has:
                if eq:
                    v = val
                elif i + 1 < len(argv):
                    i += 1
                    v = argv[i]
                else:
                    raise ParseError("option %r requires an argument" % a)
            else:
                if eq:
                    raise ParseError("option %r does not take an argument" % a)
                v = True
            out.append((key, v))
            i += 1
            continue
        j = 1
        while j < len(a):
            ch = a[j]
            pos = SHORTOPTS.find(ch)
            if ch == ":" or pos < 0:
                raise ParseError("invalid option -%s" % ch)
            if pos + 1 < len(SHORTOPTS) and SHORTOPTS[pos + 1] == ":":
                if j + 1 < len(a):
                    v = a[j + 1:]
                elif i + 1 < len(argv):
                    i += 1
                    v = argv[i]
                else:
                    raise ParseError("option -%s requires an argument" % ch)
                out.append((ch, v))
                break
            out.append((ch, True))
            j += 1
        i += 1
    return out


def qdev_opts(argv, posixly_correct=False):
    """The options a qdev-host takes from argv: the last value of each wins (qdev-host.c assigns opt.* per occurrence)."""
    o = {"kms": "", "kms_standby": 0, "control": "", "panel_id": "", "vm_name": "", "display_slot_p2p": "",
         "on_connect": "", "on_disconnect": ""}
    for key, v in gnu_getopt_long(argv, posixly_correct):
        if key == 1:
            o["on_connect"] = v
        elif key == 2:
            o["on_disconnect"] = v
        elif key == "K":
            o["kms"] = v
        elif key == 13:
            o["kms_standby"] = 1
        elif key == 10:
            o["control"] = v
        elif key == 14:
            o["panel_id"] = v
        elif key == "V":
            o["vm_name"] = v
        elif key == 15:
            o["display_slot_p2p"] = v
    return o


def rd(path, mode="r"):
    with open(path, mode) as f:
        return f.read()


def boot_id():
    return rd(os.path.join(PROC, "sys/kernel/random/boot_id")).strip()


def stat_fields(pid):
    s = rd(os.path.join(PROC, str(pid), "stat"))
    rest = s[s.rindex(")") + 2:].split()
    return rest  # rest[0] = field 3 (state), rest[6] = field 9 (flags), rest[19] = field 22 (starttime)


def gone(pid):
    return not os.path.isdir(os.path.join(PROC, str(pid)))


def strip_root(p):
    if ROOT and p.startswith(ROOT + "/"):
        return p[len(ROOT):]
    return p


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


def pids():
    return sorted(int(d) for d in os.listdir(PROC) if d.isdigit())


def inspect(pid):
    """dict for a live, inspectable user process; None for a kernel thread, a zombie or a process that ended while it
    was read; raises OSError for a live process that cannot be inspected."""
    try:
        st = stat_fields(pid)
    except FileNotFoundError:
        return None
    except ProcessLookupError:
        return None
    if int(st[6]) & PF_KTHREAD or st[0] in ("Z", "X"):
        return None
    try:
        raw = rd(os.path.join(PROC, str(pid), "cmdline"), "rb")
        argv = [x.decode("utf-8", "surrogateescape") for x in raw.split(b"\0")[:-1]] if raw else []
        exe = strip_root(os.readlink(os.path.join(PROC, str(pid), "exe")))
        env = rd(os.path.join(PROC, str(pid), "environ"), "rb").split(b"\0")
    except (FileNotFoundError, ProcessLookupError):
        if gone(pid):
            return None
        raise
    if not argv:
        if gone(pid):
            return None
        raise OSError("empty cmdline of a live user process")
    return {"pid": pid, "start": st[19], "argv": argv, "exe": exe,
            "posix": any(e.startswith(b"POSIXLY_CORRECT=") for e in env)}


def is_qdev_host(p):
    base = os.path.basename(p["exe"].replace(" (deleted)", ""))
    return base == "qdev-host" or os.path.basename(p["argv"][0]) == "qdev-host"


def is_client(p, me):
    if p["pid"] in me:
        return False
    j = " ".join(p["argv"])
    if "panelctl" in os.path.basename(p["exe"]) or "panelctl" in j:
        return True
    if re.search(r"panel (take|release|lease)", j):
        return True
    if CLIENT_SHAS:
        try:
            ep = os.path.join(PROC, str(p["pid"]), "exe")
            # a panel client binary is ~50 KB; larger executables (qemu, python, ...) cannot carry a client's hash
            if os.stat(ep).st_size <= 4 << 20 and sha256_file(ep) in CLIENT_SHAS:
                return True
        except OSError:
            if not gone(p["pid"]):
                raise
    return False


def ancestors():
    me, pid = set(), os.getpid()
    while pid > 1:
        me.add(pid)
        try:
            pid = int(stat_fields(pid)[1])
        except (OSError, ValueError, IndexError):
            break
    return me


def unix_sockets():
    """From one "ss -xapn": ([(path, [pid,...])] of every listening socket under /run/qdev-host,
    [(path, [client pid,...])] of every established connection to a gpu0r control socket).  The accepted (server) end
    of a connection shows the socket path as its local address; the client is the end whose local inode is that
    end's peer inode.  A connection whose client end is not found is reported with no pids (the caller refuses it)."""
    r = subprocess.run(["ss", "-xapn"], stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=20)
    if r.returncode != 0:
        raise OSError("ss -xapn rc=%d: %s" % (r.returncode, r.stderr.decode(errors="replace").strip()))
    lis, est, byino = [], [], {}
    for line in r.stdout.decode(errors="replace").splitlines():
        f = line.split()
        if len(f) < 8 or not f[0].startswith("u_"):
            continue
        st, lpath, lino, pino = f[1], f[4], f[5], f[7]
        pp = sorted(int(x) for x in re.findall(r"pid=(\d+)", line))
        if st == "ESTAB":
            byino[lino] = pp
            if re.search(r"run/qdev-host/[^/\s]+-gpu0r/control\.sock$", lpath):
                est.append((strip_root(lpath), pino))
        elif st == "LISTEN" and re.search(r"run/qdev-host/", lpath):
            lis.append((strip_root(lpath), pp))
    return lis, [(p, byino.get(pi, [])) for p, pi in est]


def cmd_ident(pid):
    try:
        st = stat_fields(pid)
    except (FileNotFoundError, ProcessLookupError):
        return 1
    print("%s %d %s" % (boot_id(), pid, st[19]))
    return 0


def cmd_inventory():
    rc, me = 0, ancestors()
    print("BOOT %s" % boot_id())
    for pid in pids():
        try:
            p = inspect(pid)
        except OSError as e:
            print("UNINSPECTABLE pid=%d why=%s" % (pid, str(e).replace(" ", "_")))
            rc = 2
            continue
        if p is None:
            continue
        try:
            if is_client(p, me):
                print("INFLIGHT pid=%d start=%s exe=%s args=%s" % (pid, p["start"], p["exe"], " ".join(p["argv"])))
        except OSError as e:
            print("UNINSPECTABLE pid=%d why=%s" % (pid, str(e).replace(" ", "_")))
            rc = 2
        if not is_qdev_host(p):
            # a direct protocol user: any other process that names a gpu0r control socket or the panel protocol
            # (socat/nc/python with the path or "panel ..." on its command line); the caller admits only its pins
            j = " ".join(p["argv"])
            if p["pid"] not in me and (re.search(r"-gpu0r/control\.sock", j) or re.search(r"\bpanel (status|switch)\b", j)):
                print("READER pid=%d start=%s exe=%s args=%s" % (pid, p["start"], p["exe"], j))
            continue
        try:
            o = qdev_opts(p["argv"], p["posix"])
            parse = "ok"
        except ParseError as e:
            o, parse = {}, "ERR:" + str(e).replace(" ", "_")
            rc = 2
        try:
            esha = sha256_file(os.path.join(PROC, str(pid), "exe"))
        except OSError as e:
            if gone(pid):
                continue
            esha, rc = "UNREADABLE", 2
            print("UNINSPECTABLE pid=%d why=exe_unreadable_%s" % (pid, str(e).replace(" ", "_")))
        b64 = lambda s: base64.b64encode(s.encode("utf-8", "surrogateescape")).decode() if s else "-"
        print("QDEV pid=%d start=%s exe=%s sha=%s parse=%s kms=%s standby=%s control=%s vm=%s panel_id=%s slot_p2p=%s "
              "oncon=%s ondis=%s argv=%s"
              % (pid, p["start"], p["exe"], esha, parse, o.get("kms", "") or "-", o.get("kms_standby", 0),
                 o.get("control", "") or "-", o.get("vm_name", "") or "-", o.get("panel_id", "") or "-",
                 o.get("display_slot_p2p", "") or "-", b64(o.get("on_connect", "")), b64(o.get("on_disconnect", "")),
                 b64("\0".join(p["argv"]))))
    try:
        lis, est = unix_sockets()
        for path, lp in lis:
            print("SOCK path=%s pids=%s" % (path, ",".join(map(str, lp)) or "-"))
        for path, cp in est:
            print("CONN path=%s client_pids=%s" % (path, ",".join(map(str, cp)) or "-"))
    except (OSError, subprocess.SubprocessError) as e:
        print("UNINSPECTABLE sockets why=%s" % str(e).replace(" ", "_"))
        rc = 2
    print("END rc=%d" % rc)        # the caller refuses an inventory without this line (a cut-off or partial output)
    return rc


def cmd_holders():
    rc = 0
    print("BOOT %s" % boot_id())
    for pid in pids():
        try:
            p = inspect(pid)
        except OSError as e:
            print("UNINSPECTABLE pid=%d why=%s" % (pid, str(e).replace(" ", "_")))
            rc = 2
            continue
        if p is None:
            continue
        fdd = os.path.join(PROC, str(pid), "fd")
        try:
            fds = os.listdir(fdd)
        except (FileNotFoundError, ProcessLookupError):
            if gone(pid):
                continue
            print("UNINSPECTABLE pid=%d why=fd_dir_vanished_while_alive" % pid)
            rc = 2
            continue
        except OSError as e:
            print("UNINSPECTABLE pid=%d why=%s" % (pid, str(e).replace(" ", "_")))
            rc = 2
            continue
        comm = os.path.basename(p["argv"][0])
        for fd in sorted(fds, key=lambda x: int(x) if x.isdigit() else -1):
            fp = os.path.join(fdd, fd)
            try:
                t = strip_root(os.readlink(fp))
            except FileNotFoundError:
                continue  # that descriptor was closed while it was read
            except OSError as e:
                if gone(pid):
                    break
                print("UNINSPECTABLE pid=%d why=fd_%s_%s" % (pid, fd, str(e).replace(" ", "_")))
                rc = 2
                continue
            if t == "/dev/dri/card2":
                cls = "card2"
            elif t.startswith("/memfd:"):
                cls = "memfd"
            elif t == "anon_inode:dmabuf":
                cls = "dmabuf"
            else:
                continue
            try:
                s = os.stat(fp)
                obj = "%d:%d" % (s.st_dev, s.st_ino)
            except FileNotFoundError:
                continue
            except OSError as e:
                if gone(pid):
                    break
                print("UNINSPECTABLE pid=%d why=stat_fd_%s_%s" % (pid, fd, str(e).replace(" ", "_")))
                rc = 2
                continue
            print("HOLD pid=%d start=%s comm=%s class=%s fd=%s obj=%s target=%s"
                  % (pid, p["start"], comm, cls, fd, obj, t.replace(" ", "_")))
    print("END rc=%d" % rc)
    return rc


def main(a):
    if len(a) == 2 and a[0] == "ident" and a[1].isdigit():
        return cmd_ident(int(a[1]))
    if a == ["inventory"]:
        return cmd_inventory()
    if a == ["holders"]:
        return cmd_holders()
    if len(a) >= 2 and a[0] == "parse-argv":          # tests: the getopt emulation on its own
        try:
            o = qdev_opts(["qdev-host"] + a[1:])
        except ParseError as e:
            print("ERR %s" % e)
            return 2
        print(" ".join("%s=%s" % (k, o[k]) for k in sorted(o)))
        return 0
    sys.stderr.write(__doc__ if False else "usage: l125-procinv.py ident PID | inventory | holders | parse-argv ARGS...\n")
    return 64


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
