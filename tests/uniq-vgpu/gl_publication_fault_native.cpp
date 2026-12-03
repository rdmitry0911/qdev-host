// SPDX-License-Identifier: GPL-2.0-or-later
// Linux test-only boundary: fsync EIO for the selected directory or staging
// file, plus lock-inode identity and acquisition markers around flock.
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace {
bool directory_selected(int fd) {
    const char* dev = std::getenv("GL_TEST_DIR_DEV");
    const char* ino = std::getenv("GL_TEST_DIR_INO");
    struct stat st{};
    return dev && ino && syscall(SYS_fstat, fd, &st) == 0 && S_ISDIR(st.st_mode) &&
        static_cast<unsigned long long>(st.st_dev) == std::strtoull(dev, nullptr, 10) &&
        static_cast<unsigned long long>(st.st_ino) == std::strtoull(ino, nullptr, 10);
}
bool stage_selected(int fd) {
    const char* prefix = std::getenv("GL_TEST_STAGE_PREFIX");
    if (!prefix) return false;
    const std::string link = "/proc/self/fd/" + std::to_string(fd);
    char name[4096];
    const ssize_t len = readlink(link.c_str(), name, sizeof(name) - 1);
    if (len <= 0 || len >= static_cast<ssize_t>(sizeof(name) - 1)) return false;
    name[len] = '\0';
    return std::strncmp(name, prefix, std::strlen(prefix)) == 0;
}
bool lock_selected(int fd) {
    const char* dev = std::getenv("GL_TEST_LOCK_DEV");
    const char* ino = std::getenv("GL_TEST_LOCK_INO");
    struct stat st{};
    return dev && ino && syscall(SYS_fstat, fd, &st) == 0 &&
        static_cast<unsigned long long>(st.st_dev) == std::strtoull(dev, nullptr, 10) &&
        static_cast<unsigned long long>(st.st_ino) == std::strtoull(ino, nullptr, 10);
}
}

extern "C" int fsync(int fd) {
    const char* mode = std::getenv("GL_TEST_FSYNC");
    if (mode && ((std::strcmp(mode, "directory") == 0 && directory_selected(fd)) ||
                 (std::strcmp(mode, "file") == 0 && stage_selected(fd)))) {
        errno = EIO;
        return -1;
    }
    return static_cast<int>(syscall(SYS_fsync, fd));
}

extern "C" int flock(int fd, int operation) {
    const char* signal_fd = std::getenv("GL_TEST_LOCK_SIGNAL_FD");
    const bool notify = signal_fd && (operation & LOCK_EX);
    const int pipe_fd = notify ? std::atoi(signal_fd) : -1;
    if (notify) (void)syscall(SYS_write, pipe_fd, lock_selected(fd) ? "M" : "D", 1);
    const int rc = static_cast<int>(syscall(SYS_flock, fd, operation));
    if (notify && rc == 0) (void)syscall(SYS_write, pipe_fd, "E", 1);
    return rc;
}
