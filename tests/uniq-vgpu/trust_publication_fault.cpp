// SPDX-License-Identifier: GPL-2.0-or-later
// Linux test-only syscall boundaries for the native publication fixture.
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace {
void mark(const char* path) {
    if (!path || !*path) return;
    const int fd = static_cast<int>(syscall(SYS_openat, AT_FDCWD, path, O_WRONLY | O_CREAT | O_TRUNC, 0600));
    if (fd >= 0) { (void)syscall(SYS_write, fd, "seen\n", 5); (void)syscall(SYS_close, fd); }
}
void pause_before_rename() {
    const char* marker = std::getenv("UD1_RENAME_WAIT");
    const char* release = std::getenv("UD1_RENAME_RELEASE");
    if (!marker || !release) return;
    mark(marker);
    for (int i = 0; i < 5000 && access(release, F_OK) != 0; ++i) usleep(1000);
}
}
extern "C" int fsync(int fd) {
    struct stat st = {};
    if (fstat(fd, &st) == 0 && ((S_ISDIR(st.st_mode) && std::getenv("UD1_FAIL_DIRSYNC")) ||
                                 (S_ISREG(st.st_mode) && std::getenv("UD1_FAIL_FILESYNC")))) {
        mark(std::getenv("UD1_FSYNC_MARKER")); errno = EIO; return -1;
    }
    return static_cast<int>(syscall(SYS_fsync, fd));
}
extern "C" int flock(int fd, int op) noexcept {
    if (op & LOCK_EX) mark(std::getenv("UD1_LOCK_STARTED"));
    const int rc = static_cast<int>(syscall(SYS_flock, fd, op));
    if (rc == 0 && (op & LOCK_EX)) mark(std::getenv("UD1_LOCK_ACQUIRED"));
    return rc;
}
extern "C" int rename(const char* oldname, const char* newname) noexcept {
    pause_before_rename();
    return static_cast<int>(syscall(SYS_renameat, AT_FDCWD, oldname, AT_FDCWD, newname));
}
extern "C" int renameat(int olddir, const char* oldname, int newdir, const char* newname) noexcept {
    pause_before_rename();
    return static_cast<int>(syscall(SYS_renameat, olddir, oldname, newdir, newname));
}
