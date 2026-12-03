// SPDX-License-Identifier: GPL-2.0-or-later
// Test-only Linux boundary: refuse renameat2 when the native fixture requests it.
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/syscall.h>
#include <unistd.h>

extern "C" int renameat2(int olddir, const char* oldname, int newdir, const char* newname,
                         unsigned int flags) noexcept {
    const char* fail = std::getenv("UD1_RENAME_EIO");
    if (fail && std::strcmp(fail, "1") == 0) {
        const char* marker = std::getenv("UD1_RENAME_SEEN");
        if (marker) {
            const int fd = static_cast<int>(syscall(SYS_openat, AT_FDCWD, marker, O_WRONLY | O_CREAT | O_TRUNC, 0600));
            if (fd >= 0) { (void)syscall(SYS_write, fd, "seen\n", 5); (void)syscall(SYS_close, fd); }
        }
        errno = EIO; return -1;
    }
    return static_cast<int>(syscall(SYS_renameat2, olddir, oldname, newdir, newname, flags));
}
