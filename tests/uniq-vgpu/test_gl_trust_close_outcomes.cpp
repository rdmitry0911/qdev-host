// SPDX-License-Identifier: GPL-2.0-or-later
// Native black-box observations of trust-publication close failures.  The
// companion library is a scoped Linux syscall double, not a guest or GPU.
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;

static std::string read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

static void write_file(const fs::path& path, const std::string& value) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << value;
    if (!out) std::abort();
}

struct Case {
    const char* name;
    const char* close_target; // null, "lock", "directory", or "both"
    bool missing_input;
    bool fail_sync;
};

int main(int argc, char** argv) {
    if (argc != 2) { std::cerr << "usage: test_gl_trust_close_outcomes FAULT_LIBRARY\n"; return 2; }
    const char* configured_bin = std::getenv("UNIQVGPU_BIN_DIR");
    const fs::path tool = fs::absolute(configured_bin ? configured_bin : "bin") / "uniq-vgpu-gl-trust";
    const std::string shim = fs::absolute(argv[1]);
    char tmp[] = "/tmp/gl-publication-close-XXXXXX";
    if (!mkdtemp(tmp)) return 2;
    const fs::path base = tmp;
    const std::string predecessor = std::string(40, '1') + " gl\n";
    const std::string successor = std::string(40, '2') + " gl\n";
    const Case cases[] = {
        {"normal", nullptr, false, false},
        {"lock-after-rename", "lock", false, false},
        {"directory-after-rename", "directory", false, false},
        {"both-after-rename", "both", false, false},
        {"lock-after-refusal", "lock", true, false},
        {"directory-after-refusal", "directory", true, false},
        {"both-after-refusal", "both", true, false},
        {"lock-after-sync-failure", "lock", false, true},
        {"directory-after-sync-failure", "directory", false, true},
        {"both-after-sync-failure", "both", false, true},
    };
    int passed = 0, failed = 0;
    for (const Case& c : cases) {
        const fs::path dir = base / c.name;
        fs::create_directory(dir);
        const fs::path out = dir / "trust", keep = dir / "keep", marker = base / (std::string(c.name) + ".close");
        const fs::path marker_second = base / (std::string(c.name) + ".close-second");
        const fs::path sync_marker = base / (std::string(c.name) + ".sync"), log = base / (std::string(c.name) + ".log");
        write_file(out, predecessor);
        if (!c.missing_input) write_file(keep, successor);
        const bool both = c.close_target && std::string(c.close_target) == "both";
        const std::string target = !c.close_target ? "" : std::string(c.close_target) == "lock" || both
            ? (dir / ".trust.lock").string() : dir.string();
        const pid_t child = fork();
        if (child == 0) {
            const int fd = open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
            if (fd < 0 || dup2(fd, STDOUT_FILENO) < 0 || dup2(fd, STDERR_FILENO) < 0) _exit(125);
            close(fd);
            for (const char* key : {"UD1_CLOSE_TARGET", "UD1_CLOSE_MARKER", "UD1_CLOSE_TARGET_SECOND",
                                    "UD1_CLOSE_MARKER_SECOND", "UD1_SYNC_TARGET", "UD1_SYNC_MARKER"})
                unsetenv(key);
            setenv("LD_PRELOAD", shim.c_str(), 1);
            setenv("PYTHONDONTWRITEBYTECODE", "1", 1);
            if (c.close_target) {
                setenv("UD1_CLOSE_TARGET", target.c_str(), 1);
                setenv("UD1_CLOSE_MARKER", marker.c_str(), 1);
            }
            if (both) {
                setenv("UD1_CLOSE_TARGET_SECOND", dir.c_str(), 1);
                setenv("UD1_CLOSE_MARKER_SECOND", marker_second.c_str(), 1);
            }
            if (c.fail_sync) {
                setenv("UD1_SYNC_TARGET", dir.c_str(), 1);
                setenv("UD1_SYNC_MARKER", sync_marker.c_str(), 1);
            }
            execlp("python3", "python3", tool.c_str(), out.c_str(), "--keep", keep.c_str(), nullptr);
            _exit(126);
        }
        if (child < 0) return 2;
        int status = 0;
        while (waitpid(child, &status, 0) < 0) if (errno != EINTR) return 2;
        const int rc = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        const std::string bytes = read_file(out), message = read_file(log);
        const bool observed_close = (!c.close_target || read_file(marker) == "seen\n") &&
                                    (!both || read_file(marker_second) == "seen\n");
        const bool observed_sync = !c.fail_sync || read_file(sync_marker) == "seen\n";
        bool outcome = false;
        if (!c.close_target) {
            outcome = rc == 0 && bytes.find(successor) != std::string::npos;
        } else if (c.missing_input) {
            outcome = rc == 1 && bytes == predecessor && message.find("cannot open") != std::string::npos &&
                      message.find("clos") != std::string::npos;
        } else {
            outcome = rc == 2 && bytes.find(successor) != std::string::npos &&
                      message.find("published") != std::string::npos && message.find("clos") != std::string::npos &&
                      (!c.fail_sync || message.find("directory sync failed") != std::string::npos);
        }
        const bool both_reported = !both || (message.find("lock") != std::string::npos &&
                                             message.find("directory") != std::string::npos);
        const bool ok = observed_close && observed_sync && outcome && both_reported &&
                        message.find("Traceback") == std::string::npos;
        std::cout << (ok ? "PASS " : "FAIL ") << c.name << " rc=" << rc << "\n";
        if (ok) ++passed;
        else { ++failed; std::cout << message << '\n'; }
    }
    fs::remove_all(base);
    std::cout << "RESULT " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
