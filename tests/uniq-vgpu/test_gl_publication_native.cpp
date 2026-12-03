// SPDX-License-Identifier: GPL-2.0-or-later
// Native production-CLI checks for the trust writer's publication contract.
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {
std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}
void write_file(const std::string& path, const std::string& value) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << value;
    if (!out) std::abort();
}
std::string read_fd(int fd) {
    std::string out;
    char buf[1024];
    ssize_t n;
    while ((n = read(fd, buf, sizeof(buf))) > 0) out.append(buf, static_cast<size_t>(n));
    return out;
}
struct Result { int rc; std::string log; };
pid_t start(const std::vector<std::string>& command, const std::string& log, const std::string& shim,
            const std::string& mode, const std::string& dir, int signal_fd = -1) {
    struct stat st{};
    if (stat(dir.c_str(), &st) != 0) return -1;
    const pid_t pid = fork();
    if (pid != 0) return pid;
    const int fd = open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0 || dup2(fd, STDOUT_FILENO) < 0 || dup2(fd, STDERR_FILENO) < 0) _exit(125);
    close(fd);
    setenv("PYTHONDONTWRITEBYTECODE", "1", 1);
    setenv("LD_PRELOAD", shim.c_str(), 1);
    setenv("GL_TEST_FSYNC", mode.c_str(), 1);
    setenv("GL_TEST_DIR_DEV", std::to_string(static_cast<unsigned long long>(st.st_dev)).c_str(), 1);
    setenv("GL_TEST_DIR_INO", std::to_string(static_cast<unsigned long long>(st.st_ino)).c_str(), 1);
    setenv("GL_TEST_STAGE_PREFIX", (dir + "/.trust.txt.").c_str(), 1);
    if (signal_fd >= 0) {
        struct stat lock_st{};
        if (stat((dir + "/.trust.txt.lock").c_str(), &lock_st) != 0) _exit(125);
        setenv("GL_TEST_LOCK_DEV", std::to_string(static_cast<unsigned long long>(lock_st.st_dev)).c_str(), 1);
        setenv("GL_TEST_LOCK_INO", std::to_string(static_cast<unsigned long long>(lock_st.st_ino)).c_str(), 1);
        setenv("GL_TEST_LOCK_SIGNAL_FD", std::to_string(signal_fd).c_str(), 1);
    } else unsetenv("GL_TEST_LOCK_SIGNAL_FD");
    std::vector<char*> args;
    for (const auto& arg : command) args.push_back(const_cast<char*>(arg.c_str()));
    args.push_back(nullptr);
    execvp(args[0], args.data());
    _exit(126);
}
Result finish(pid_t pid, const std::string& log) {
    if (pid < 0) return {-1, "fork failed"};
    int status = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    for (;;) {
        const pid_t got = waitpid(pid, &status, WNOHANG);
        if (got == pid) return {WIFEXITED(status) ? WEXITSTATUS(status) : -1, read_file(log)};
        if (got < 0 && errno != EINTR) return {-1, "waitpid failed"};
        if (std::chrono::steady_clock::now() >= deadline) {
            kill(pid, SIGKILL);
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
            return {-1, "child timed out\n" + read_file(log)};
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}
bool read_signal(int fd, char expected, int timeout_ms) {
    pollfd pfd{fd, POLLIN, 0};
    int rc;
    do { rc = poll(&pfd, 1, timeout_ms); } while (rc < 0 && errno == EINTR);
    if (rc <= 0 || !(pfd.revents & POLLIN)) return false;
    char c = 0;
    return read(fd, &c, 1) == 1 && c == expected;
}
}

int main(int argc, char** argv) {
    if (argc != 2) { std::cerr << "usage: test-gl-publication <test-shim.so>\n"; return 2; }
    const std::string shim = std::filesystem::absolute(argv[1]);
    const char* configured_bin = std::getenv("UNIQVGPU_BIN_DIR");
    const std::string bin = std::filesystem::absolute(configured_bin ? configured_bin : "bin");
    const std::string writer = bin + "/uniq-vgpu-gl-trust";
    char tmp[] = "/tmp/gl-publication-native-XXXXXX";
    if (!mkdtemp(tmp)) return 2;
    const std::string root = tmp, old_row = std::string(40, 'a') + " gl\n", new_row = std::string(40, 'b') + " gl\n";
    int n = 0, passed = 0, failed = 0;
    auto check = [&](const std::string& name, bool ok, const Result& r) {
        std::cout << (ok ? "PASS " : "FAIL ") << name << " rc=" << r.rc << '\n';
        if (ok) ++passed; else { ++failed; std::cout << "  " << r.log << '\n'; }
    };
    auto path_for = [&](const std::string& tag) {
        const std::string dir = root + "/" + tag;
        std::filesystem::create_directories(dir);
        write_file(dir + "/trust.txt", old_row);
        write_file(dir + "/new.txt", new_row);
        return dir;
    };
    auto run_case = [&](const std::string& dir, const std::string& mode) {
        const std::string log = root + "/call-" + std::to_string(++n) + ".log";
        return finish(start({"python3", writer, dir + "/trust.txt", "--keep", dir + "/new.txt"}, log, shim, mode, dir), log);
    };

    const std::string normal = path_for("normal"), sentinel = normal + "/victim";
    write_file(sentinel, "untouched\n");
    if (symlink(sentinel.c_str(), (normal + "/trust.txt.tmp").c_str()) != 0) return 2;
    const int normal_reader = open((normal + "/trust.txt").c_str(), O_RDONLY);
    const Result normal_result = run_case(normal, "none");
    check("normal atomic publication", normal_reader >= 0 && normal_result.rc == 0 && read_fd(normal_reader) == old_row &&
          read_file(normal + "/trust.txt").find(new_row) != std::string::npos &&
          std::filesystem::is_symlink(normal + "/trust.txt.tmp") && read_file(sentinel) == "untouched\n", normal_result);
    if (normal_reader >= 0) close(normal_reader);

    const std::string before = path_for("before");
    const Result before_result = run_case(before, "file");
    bool no_temp = true;
    for (const auto& entry : std::filesystem::directory_iterator(before))
        if (entry.path().filename().string().find(".trust.txt.") == 0 && entry.path().extension() == ".new") no_temp = false;
    check("file sync refusal preserves predecessor", before_result.rc == 1 &&
          read_file(before + "/trust.txt") == old_row && no_temp, before_result);

    const std::string after = path_for("after");
    const int old_reader = open((after + "/trust.txt").c_str(), O_RDONLY);
    const Result after_result = run_case(after, "directory");
    check("directory sync reports visible uncertain update", old_reader >= 0 && after_result.rc == 2 &&
          read_fd(old_reader) == old_row && read_file(after + "/trust.txt").find(new_row) != std::string::npos &&
          after_result.log.find("durability") != std::string::npos, after_result);
    if (old_reader >= 0) close(old_reader);

    const std::string actual = path_for("actual"), route = root + "/route";
    std::filesystem::create_directories(actual + "/child");
    if (symlink((actual + "/child").c_str(), route.c_str()) != 0) return 2;
    const int held = open((actual + "/.trust.txt.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (held < 0 || flock(held, LOCK_EX) != 0) return 2;
    int signals[2];
    if (pipe(signals) != 0) return 2;
    const std::string log = root + "/lock.log", alias = route + "/../trust.txt";
    const pid_t child = start({"python3", writer, alias, "--keep", alias, "--keep", actual + "/new.txt"}, log, shim, "none", actual, signals[1]);
    close(signals[1]);
    const bool matched_lock = read_signal(signals[0], 'M', 5000);
    const bool entered_early = matched_lock && read_signal(signals[0], 'E', 500);
    const bool unchanged_while_held = read_file(actual + "/trust.txt") == old_row;
    flock(held, LOCK_UN);
    close(held);
    const bool entered_after = entered_early || read_signal(signals[0], 'E', 5000);
    close(signals[0]);
    const Result lock_result = finish(child, log);
    const std::string final = read_file(actual + "/trust.txt");
    check("aliases share publication lock", matched_lock && !entered_early && unchanged_while_held && entered_after &&
          lock_result.rc == 0 && final.find(old_row) != std::string::npos && final.find(new_row) != std::string::npos, lock_result);

    std::filesystem::remove_all(root);
    std::cout << "RESULT " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
