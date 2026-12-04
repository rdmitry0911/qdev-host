"""Test-only observer for actual per-VM flock contention; no device doubles."""
import errno
import fcntl


def trace_flock(report, selected):
    original = fcntl.flock

    def observed(fd, operation):
        if operation == fcntl.LOCK_EX and selected():
            try:
                original(fd, operation | fcntl.LOCK_NB)
            except OSError as exc:
                if exc.errno not in (errno.EACCES, errno.EAGAIN):
                    raise
                report("blocked")
            else:
                original(fd, fcntl.LOCK_UN)
                report("free")
        return original(fd, operation)

    fcntl.flock = observed
