// SPDX-License-Identifier: GPL-2.0-or-later
// Native CLI contract test for the trust writer's ipsw output boundary.
// The same executable acts as a bounded ipsw output double in child mode.
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {
const std::string hash64(64, 'a');
const std::string hash40(40, 'b');
constexpr const char* kPin = "8f1864f5bba88c957318c72577d36013c8aadfb2";

int fake_ipsw(const std::string& kind) {
    if (kind == "valid64") std::cout << "\tCDHash:      " << hash64 << " (computed)\n";
    else if (kind == "valid40") std::cout << "CDHash: " << hash40 << "\n";
    else if (kind == "other_field") std::cout << "\tOtherCDHash: " << hash64 << " (computed)\n";
    else if (kind == "attached_suffix") std::cout << "\tCDHash: " << hash64 << "z (computed)\n";
    else if (kind == "attached_punctuation") std::cout << "\tCDHash: " << hash64 << ", (computed)\n";
    else if (kind == "duplicate_invalid") std::cout << "CDHash: " << hash64 << " (computed)\nCDHash: invalid\n";
    else if (kind == "duplicate_valid") std::cout << "CDHash: " << hash64 << "\nCDHash: " << hash40 << "\n";
    else if (kind == "short") std::cout << "CDHash: " << std::string(39, 'a') << "\n";
    else if (kind == "nonzero") { std::cout << "CDHash: " << hash64 << " (computed)\n"; return 1; }
    else if (kind == "invalid_stdout") {
        std::cout << "CDHash: " << hash64 << " (computed)\n";
        std::cout.put(static_cast<char>(0xff));
    } else if (kind == "invalid_stderr" || kind == "invalid_stderr_nonzero") {
        std::cout << "CDHash: " << hash64 << " (computed)\n";
        std::cerr.put(static_cast<char>(0xff));
        if (kind == "invalid_stderr_nonzero") return 1;
    }
    else return 64;
    return 0;
}

std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

int invoke(const std::string& tool, const std::string& tar, const std::string& out,
           const std::string& log, const std::string& ipsw, const std::string& kind) {
    const pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        const int fd = open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd < 0 || dup2(fd, STDOUT_FILENO) < 0 || dup2(fd, STDERR_FILENO) < 0) _exit(125);
        close(fd);
        setenv("IPSW", ipsw.c_str(), 1);
        setenv("GL_FIELD_CASE", kind.c_str(), 1);
        execlp("python3", "python3", tool.c_str(), out.c_str(), "--gl", tar.c_str(),
               static_cast<char*>(nullptr));
        _exit(126);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc == 5 && std::string(argv[1]) == "macho" && std::string(argv[2]) == "info" &&
        std::string(argv[3]) == "--sig") {
        const char* kind = std::getenv("GL_FIELD_CASE");
        return kind ? fake_ipsw(kind) : 64;
    }
    char self[4096];
    const ssize_t len = readlink("/proc/self/exe", self, sizeof(self) - 1);
    if (len <= 0 || len >= static_cast<ssize_t>(sizeof(self) - 1)) return 2;
    self[len] = '\0';
    const char* bin = std::getenv("UNIQVGPU_BIN_DIR");
    const char* tar_override = std::getenv("UNIQVGPU_GL_TAR");
    const std::string tool = std::string(bin ? bin : "bin") + "/uniq-vgpu-gl-trust";
    const std::string tar = tar_override ? tar_override :
        "/srv/project/apple-virgl-wt-cursor-frame0/evidence/runs/hzbp-fwdcap-20261127/bundle/UniqVGPUGL.bundle.tar";
    char tmp[] = "/tmp/gl-trust-fields-XXXXXX";
    if (!mkdtemp(tmp)) return 2;
    const std::vector<std::pair<std::string, std::string>> cases = {
        {"valid64", hash64.substr(0, 40)}, {"valid40", hash40},
        {"other_field", ""}, {"attached_suffix", ""}, {"attached_punctuation", ""},
        {"duplicate_invalid", ""}, {"duplicate_valid", ""}, {"short", ""}, {"nonzero", ""},
        {"invalid_stdout", ""}, {"invalid_stderr", ""}, {"invalid_stderr_nonzero", ""},
        {"real_ipsw", kPin},
    };
    int failed = 0;
    for (const auto& [kind, expected] : cases) {
        const std::string out = std::string(tmp) + "/" + kind + ".txt";
        const std::string log = std::string(tmp) + "/" + kind + ".log";
        { std::ofstream initial(out, std::ios::binary); initial << "predecessor\n"; }
        const int rc = invoke(tool, tar, out, log, kind == "real_ipsw" ? "/home/dima/bin/ipsw" : self, kind);
        const std::string result = read_file(out);
        const std::string message = read_file(log);
        const bool bad_encoding = kind.rfind("invalid_", 0) == 0;
        const bool ok = expected.empty() ? (rc == 1 && result == "predecessor\n" &&
                                             message.find("Traceback") == std::string::npos &&
                                             (!bad_encoding || message.find("invalid UTF-8") != std::string::npos))
                                         : (rc == 0 && result.find(expected + " gl\n") != std::string::npos);
        std::cout << (ok ? "PASS " : "FAIL ") << kind << " rc=" << rc << '\n';
        if (!ok) { ++failed; std::cout << "  " << message << '\n'; }
    }
    std::filesystem::remove_all(tmp);
    std::cout << "RESULT " << (cases.size() - failed) << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
