// SPDX-License-Identifier: GPL-2.0-or-later
// Test-only Linux syscall faults confined to the archive executable stage.
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace {
bool wanted(const char* operation) {
    const char* value = std::getenv("UD1_STAGE_FAULT");
    if (!value) return false;
    const size_t size = std::strlen(operation);
    for (const char* start = value; *start;) {
        const char* end = std::strchr(start, '+');
        const size_t length = end ? static_cast<size_t>(end - start) : std::strlen(start);
        if (length == size && std::strncmp(start, operation, size) == 0) return true;
        if (!end) break;
        start = end + 1;
    }
    return false;
}
bool stage(const char* path) { return path && std::strstr(path, "/uniq-vgpu-gl-trust-"); }
bool executable(const char* path) {
    if (!stage(path)) return false;
    const char* leaf = std::strrchr(path, '/');
    return leaf && (!std::strcmp(leaf, "/UniqVGPUGL") || !std::strcmp(leaf, "/UVGAVD"));
}
bool fd_is_stage(int fd, bool need_file) {
    char link[64], path[4096];
    std::snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    const ssize_t n = static_cast<ssize_t>(syscall(SYS_readlinkat, AT_FDCWD, link, path, sizeof(path) - 1));
    if (n < 0 || n >= static_cast<ssize_t>(sizeof(path) - 1)) return false;
    path[n] = '\0';
    return need_file ? executable(path) : stage(path);
}
void mark(const char* operation) {
    const char* secondary = std::getenv("UD1_STAGE_SECONDARY");
    const char* marker = std::getenv(secondary && std::strcmp(secondary, operation) == 0
                                         ? "UD1_STAGE_SECOND_MARKER" : "UD1_STAGE_MARKER");
    if (!marker) return;
    const int fd = static_cast<int>(syscall(SYS_openat, AT_FDCWD, marker, O_WRONLY | O_CREAT | O_TRUNC, 0600));
    if (fd >= 0) { (void)syscall(SYS_write, fd, "seen\n", 5); (void)syscall(SYS_close, fd); }
}
int open_at(int dirfd, const char* path, int flags, mode_t mode) {
    if (wanted("open") && executable(path)) { mark("open"); errno = ENOSPC; return -1; }
    return static_cast<int>(syscall(SYS_openat, dirfd, path, flags, mode));
}
mode_t open_mode(int flags, va_list args) {
    const bool has_mode = (flags & O_CREAT) || (flags & O_TMPFILE) == O_TMPFILE;
    return has_mode ? static_cast<mode_t>(va_arg(args, int)) : 0;
}
}

extern "C" int mkdir(const char* path, mode_t mode) noexcept {
    if (wanted("mkdir") && stage(path)) { mark("mkdir"); errno = ENOSPC; return -1; }
    return static_cast<int>(syscall(SYS_mkdirat, AT_FDCWD, path, mode));
}
extern "C" int open(const char* path, int flags, ...) {
    va_list args; va_start(args, flags); const mode_t mode = open_mode(flags, args); va_end(args);
    return open_at(AT_FDCWD, path, flags, mode);
}
extern "C" int open64(const char* path, int flags, ...) {
    va_list args; va_start(args, flags); const mode_t mode = open_mode(flags, args); va_end(args);
    return open_at(AT_FDCWD, path, flags, mode);
}
extern "C" int openat(int dirfd, const char* path, int flags, ...) {
    va_list args; va_start(args, flags); const mode_t mode = open_mode(flags, args); va_end(args);
    return open_at(dirfd, path, flags, mode);
}
extern "C" int openat64(int dirfd, const char* path, int flags, ...) {
    va_list args; va_start(args, flags); const mode_t mode = open_mode(flags, args); va_end(args);
    return open_at(dirfd, path, flags, mode);
}
extern "C" ssize_t write(int fd, const void* data, size_t count) {
    if (wanted("write") && fd_is_stage(fd, true)) { mark("write"); errno = ENOSPC; return -1; }
    return static_cast<ssize_t>(syscall(SYS_write, fd, data, count));
}
extern "C" int close(int fd) {
    static bool fired = false;
    const bool fail = !fired && wanted("close") && fd_is_stage(fd, true);
    const int rc = static_cast<int>(syscall(SYS_close, fd));
    if (fail && rc == 0) { fired = true; mark("close"); errno = EIO; return -1; }
    return rc;
}
extern "C" int unlinkat(int dirfd, const char* path, int flags) noexcept {
    const bool fail = wanted("unlink") && !(flags & AT_REMOVEDIR) && fd_is_stage(dirfd, false) &&
                      (!std::strcmp(path, "UniqVGPUGL") || !std::strcmp(path, "UVGAVD"));
    const int rc = static_cast<int>(syscall(SYS_unlinkat, dirfd, path, flags));
    if (fail && rc == 0) { mark("unlink"); errno = EIO; return -1; }
    return rc;
}
extern "C" int rmdir(const char* path) noexcept {
    const bool fail = wanted("rmdir") && stage(path);
    const int rc = static_cast<int>(syscall(SYS_unlinkat, AT_FDCWD, path, AT_REMOVEDIR));
    if (fail && rc == 0) { mark("rmdir"); errno = EIO; return -1; }
    return rc;
}
