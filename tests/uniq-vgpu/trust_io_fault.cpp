// SPDX-License-Identifier: GPL-2.0-or-later
// Test-only Linux syscall boundary: inject EIO only for one specified inode.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace {
bool target(int fd) {
    const char* device = std::getenv("UD1_IO_DEV");
    const char* inode = std::getenv("UD1_IO_INO");
    if (!device || !inode) return false;
    struct stat st{};
    if (syscall(SYS_fstat, fd, &st) != 0) return false;
    return static_cast<unsigned long long>(st.st_dev) == std::strtoull(device, nullptr, 10) &&
           static_cast<unsigned long long>(st.st_ino) == std::strtoull(inode, nullptr, 10);
}
bool selected(int fd, const char* operation) {
    const char* mode = std::getenv("UD1_IO_FAULT");
    if (!mode || !target(fd)) return false;
    const size_t wanted = std::strlen(operation);
    for (const char* start = mode; *start;) {
        const char* end = std::strchr(start, '+');
        const size_t size = end ? static_cast<size_t>(end - start) : std::strlen(start);
        if (size == wanted && std::strncmp(start, operation, size) == 0) return true;
        if (!end) break;
        start = end + 1;
    }
    return false;
}
}

extern "C" int fstat(int fd, struct stat* st) noexcept {
    if (selected(fd, "fstat")) { errno = EIO; return -1; }
    const int rc = static_cast<int>(syscall(SYS_fstat, fd, st));
    if (rc == 0 && selected(fd, "negative_size")) st->st_size = -1;
    return rc;
}
extern "C" int fstat64(int fd, struct stat64* st) noexcept {
    if (selected(fd, "fstat")) { errno = EIO; return -1; }
    const int rc = static_cast<int>(syscall(SYS_fstat, fd, st));
    if (rc == 0 && selected(fd, "negative_size")) st->st_size = -1;
    return rc;
}
extern "C" ssize_t read(int fd, void* buffer, size_t count) {
    if (selected(fd, "read")) { errno = selected(fd, "close") ? ENOSPC : EIO; return -1; }
    return static_cast<ssize_t>(syscall(SYS_read, fd, buffer, count));
}
extern "C" int close(int fd) {
    const bool fail = selected(fd, "close");
    const int rc = static_cast<int>(syscall(SYS_close, fd));
    if (rc == 0 && fail) { errno = EIO; return -1; }
    return rc;
}
