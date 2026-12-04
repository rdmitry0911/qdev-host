// SPDX-License-Identifier: GPL-2.0-or-later
// Test-only Linux syscall boundaries.  Errors are scoped to one chosen inode.
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace {
bool matches(int fd, const char* target) {
    struct stat current = {}, wanted = {};
    return target && fstat(fd, &current) == 0 && stat(target, &wanted) == 0 &&
           current.st_dev == wanted.st_dev && current.st_ino == wanted.st_ino;
}
void mark(const char* path) {
    if (!path) return;
    const int fd = static_cast<int>(syscall(SYS_openat, AT_FDCWD, path, O_WRONLY | O_CREAT | O_TRUNC, 0600));
    if (fd >= 0) { (void)syscall(SYS_write, fd, "seen\n", 5); (void)syscall(SYS_close, fd); }
}
}

extern "C" int fsync(int fd) {
    if (matches(fd, std::getenv("UD1_SYNC_TARGET"))) {
        mark(std::getenv("UD1_SYNC_MARKER"));
        errno = EIO;
        return -1;
    }
    return static_cast<int>(syscall(SYS_fsync, fd));
}

extern "C" int close(int fd) {
    static bool fired = false, fired_second = false;
    const bool fail = !fired && matches(fd, std::getenv("UD1_CLOSE_TARGET"));
    const bool fail_second = !fired_second && matches(fd, std::getenv("UD1_CLOSE_TARGET_SECOND"));
    // On Linux a failed close may have released the descriptor already. Model
    // that outcome and never make the caller retry an indeterminate fd.
    const int result = static_cast<int>(syscall(SYS_close, fd));
    if (fail || fail_second) {
        if (fail) { fired = true; mark(std::getenv("UD1_CLOSE_MARKER")); }
        if (fail_second) { fired_second = true; mark(std::getenv("UD1_CLOSE_MARKER_SECOND")); }
        errno = EIO;
        return -1;
    }
    return result;
}
