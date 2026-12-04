// SPDX-License-Identifier: GPL-2.0-or-later
// Native CLI observations of archive-stage errors for both bundle families.
// The syscall and ipsw boundaries are test doubles, not guest/GPU evidence.
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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
// The ustar fixture is the same construction used by test_gl_trust_namespace.
static void make_tar(const fs::path& path, const std::string& name, bool valid_header, bool large) {
    const std::string member = name + ".bundle/Contents/MacOS/" + name;
    std::string bytes(large ? 16384 : 64, '\0');
    if (valid_header) { bytes[0] = static_cast<char>(0xcf); bytes[1] = static_cast<char>(0xfa);
                        bytes[2] = static_cast<char>(0xed); bytes[3] = static_cast<char>(0xfe); }
    bytes[4] = 7; bytes[7] = 1; bytes[12] = 6;
    std::array<char, 512> h{};
    std::memcpy(h.data(), member.data(), member.size());
    std::snprintf(h.data() + 100, 8, "%07o", 0644);
    std::snprintf(h.data() + 108, 8, "%07o", 0);
    std::snprintf(h.data() + 116, 8, "%07o", 0);
    std::snprintf(h.data() + 124, 12, "%011llo", static_cast<unsigned long long>(bytes.size()));
    std::snprintf(h.data() + 136, 12, "%011o", 0);
    std::memset(h.data() + 148, ' ', 8);
    h[156] = '0'; std::memcpy(h.data() + 257, "ustar", 5); h[263] = '0'; h[264] = '0';
    unsigned sum = 0;
    for (const unsigned char c : h) sum += c;
    std::snprintf(h.data() + 148, 8, "%06o", sum); h[154] = '\0'; h[155] = ' ';
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(h.data(), h.size()); out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    const std::array<char, 512> zero{};
    out.write(zero.data(), static_cast<std::streamsize>((512 - bytes.size() % 512) % 512));
    out.write(zero.data(), zero.size()); out.write(zero.data(), zero.size());
    if (!out) std::abort();
}

struct Case { const char* name; const char* fault; bool invalid_header; bool large; const char* secondary; };

int main(int argc, char** argv) {
    if (argc == 5 && std::string(argv[1]) == "macho" && std::string(argv[2]) == "info" &&
        std::string(argv[3]) == "--sig") {
        std::cout << "\tCDHash: " << std::string(64, 'a') << " (computed)\n";
        return 0;
    }
    if (argc != 2) { std::cerr << "usage: test_gl_trust_stage_io FAULT_LIBRARY\n"; return 2; }
    char self[4096];
    const ssize_t self_n = readlink("/proc/self/exe", self, sizeof(self) - 1);
    if (self_n <= 0 || self_n >= static_cast<ssize_t>(sizeof(self) - 1)) return 2;
    self[self_n] = '\0';
    const char* configured_bin = std::getenv("UNIQVGPU_BIN_DIR");
    const fs::path tool = fs::absolute(configured_bin ? configured_bin : "bin") / "uniq-vgpu-gl-trust";
    const std::string shim = fs::absolute(argv[1]);
    char tmp[] = "/tmp/gl-trust-stage-XXXXXX";
    if (!mkdtemp(tmp)) return 2;
    const fs::path base = tmp, temporary = base / "temporary";
    fs::create_directory(temporary);
    const Case cases[] = {{"normal", nullptr, false, false, nullptr}, {"mkdir", "mkdir", false, false, nullptr},
                          {"open", "open", false, false, nullptr}, {"write", "write", false, false, nullptr},
                          {"close", "close", false, false, nullptr}, {"unlink", "unlink", false, false, nullptr},
                          {"rmdir", "rmdir", false, false, nullptr},
                          {"rmdir-after-invalid-header", "rmdir", true, false, nullptr},
                          {"write-and-close", "write+close", false, true, "close"},
                          {"write-and-clean", "write+rmdir", false, true, "rmdir"},
                          {"close-and-clean", "close+rmdir", false, false, "rmdir"}};
    int passed = 0, failed = 0;
    for (const std::string family : {"gl", "avd"}) {
        const std::string name = family == "gl" ? "UniqVGPUGL" : "UVGAVD";
        for (const Case& c : cases) {
            const std::string tag = family + "-" + c.name;
            const fs::path tar = base / (tag + ".tar"), out = base / (tag + ".trust");
            const fs::path marker = base / (tag + ".marker"), marker_second = base / (tag + ".marker-second");
            const fs::path log = base / (tag + ".log");
            make_tar(tar, name, !c.invalid_header, c.large);
            write_file(out, "predecessor\n");
            const pid_t child = fork();
            if (child == 0) {
                const int fd = open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
                if (fd < 0 || dup2(fd, STDOUT_FILENO) < 0 || dup2(fd, STDERR_FILENO) < 0) _exit(125);
                close(fd);
                for (const char* key : {"UD1_STAGE_FAULT", "UD1_STAGE_MARKER", "UD1_STAGE_SECONDARY",
                                        "UD1_STAGE_SECOND_MARKER"}) unsetenv(key);
                setenv("LD_PRELOAD", shim.c_str(), 1);
                setenv("PYTHONDONTWRITEBYTECODE", "1", 1);
                setenv("TMPDIR", temporary.c_str(), 1);
                setenv("IPSW", self, 1);
                if (c.fault) { setenv("UD1_STAGE_FAULT", c.fault, 1); setenv("UD1_STAGE_MARKER", marker.c_str(), 1); }
                if (c.secondary) {
                    setenv("UD1_STAGE_SECONDARY", c.secondary, 1);
                    setenv("UD1_STAGE_SECOND_MARKER", marker_second.c_str(), 1);
                }
                const std::string option = "--" + family;
                execlp("python3", "python3", tool.c_str(), out.c_str(), option.c_str(), tar.c_str(), nullptr);
                _exit(126);
            }
            if (child < 0) return 2;
            int status = 0;
            while (waitpid(child, &status, 0) < 0) if (errno != EINTR) return 2;
            const int rc = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
            const std::string output = read_file(out), message = read_file(log);
            bool ok = false;
            if (!c.fault) {
                ok = rc == 0 && output.find(std::string(40, 'a') + " " + family + "\n") != std::string::npos;
            } else {
                ok = rc == 1 && read_file(marker) == "seen\n" && output == "predecessor\n" &&
                     (!c.secondary || read_file(marker_second) == "seen\n") &&
                     message.find("Traceback") == std::string::npos && message.find(tar.string()) != std::string::npos &&
                     (message.find("stage") != std::string::npos || message.find("clean") != std::string::npos) &&
                     (!c.invalid_header || message.find("not a thin") != std::string::npos) &&
                     (!c.large || message.find("No space left on device") != std::string::npos) &&
                     (!c.secondary || message.find(std::string("cannot ") +
                       (std::string(c.secondary) == "rmdir" ? "clean" : "close")) != std::string::npos);
            }
            std::cout << (ok ? "PASS " : "FAIL ") << tag << " rc=" << rc << '\n';
            if (ok) ++passed;
            else { ++failed; std::cout << message << '\n'; }
        }
    }
    fs::remove_all(base);
    std::cout << "RESULT " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
