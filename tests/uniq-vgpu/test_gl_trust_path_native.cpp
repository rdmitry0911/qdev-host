// SPDX-License-Identifier: GPL-2.0-or-later
// Native CLI check that the writer inspects the actual symlink/.. input.
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <string>
#include <vector>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;
namespace {
std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}
void write_file(const fs::path& p, const std::string& value) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(value.data(), static_cast<std::streamsize>(value.size()));
    if (!out) std::abort();
}
std::string macho(char marker) {
    std::string bytes(64, '\0');
    bytes[0] = static_cast<char>(0xcf); bytes[1] = static_cast<char>(0xfa);
    bytes[2] = static_cast<char>(0xed); bytes[3] = static_cast<char>(0xfe);
    bytes[4] = 7; bytes[7] = 1; bytes[12] = 6; bytes[63] = marker;
    return bytes;
}
struct Result { int rc; std::string log; };
Result run(const std::vector<std::string>& command, const fs::path& log, const std::string& ipsw) {
    const pid_t pid = fork();
    if (pid < 0) return {-1, "fork failed"};
    if (pid == 0) {
        const int fd = open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd < 0 || dup2(fd, STDOUT_FILENO) < 0 || dup2(fd, STDERR_FILENO) < 0) _exit(125);
        close(fd);
        setenv("PYTHONDONTWRITEBYTECODE", "1", 1);
        setenv("IPSW", ipsw.c_str(), 1);
        std::vector<char*> args;
        for (const auto& arg : command) args.push_back(const_cast<char*>(arg.c_str()));
        args.push_back(nullptr);
        execvp(args[0], args.data());
        _exit(126);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) if (errno != EINTR) return {-1, "waitpid failed"};
    return {WIFEXITED(status) ? WEXITSTATUS(status) : -1, read_file(log)};
}
}

int main(int argc, char** argv) {
    if (argc == 5 && std::string(argv[1]) == "macho" && std::string(argv[2]) == "info" &&
        std::string(argv[3]) == "--sig") {
        const std::string bytes = read_file(argv[4]);
        if (bytes.size() != 64 || (bytes.back() != 'A' && bytes.back() != 'B')) return 64;
        std::cout << "\tCDHash: " << std::string(64, bytes.back() == 'A' ? 'a' : 'b') << " (computed)\n";
        return 0;
    }
    if (argc != 1) return 2;
    char self[4096];
    const ssize_t len = readlink("/proc/self/exe", self, sizeof(self) - 1);
    if (len <= 0 || len >= static_cast<ssize_t>(sizeof(self) - 1)) return 2;
    self[len] = '\0';
    const char* configured_bin = std::getenv("UNIQVGPU_BIN_DIR");
    const fs::path tool = fs::absolute(configured_bin ? configured_bin : "bin") / "uniq-vgpu-gl-trust";
    char tmp[] = "/tmp/gl-trust-path-XXXXXX";
    if (!mkdtemp(tmp)) return 2;
    const fs::path base = tmp, actual = base / "actual", alias = base / "alias";
    fs::create_directories(actual / "child");
    for (const auto& p : {actual / "UniqVGPUGL.bundle", base / "UniqVGPUGL.bundle"})
        fs::create_directories(p / "Contents/MacOS");
    write_file(actual / "UniqVGPUGL.bundle/Contents/MacOS/UniqVGPUGL", macho('A'));
    write_file(base / "UniqVGPUGL.bundle/Contents/MacOS/UniqVGPUGL", macho('B'));
    fs::create_symlink(actual / "child", alias);
    int serial = 0, passed = 0, failed = 0;
    auto call = [&](const std::vector<std::string>& command) {
        return run(command, base / ("run-" + std::to_string(++serial) + ".log"), self);
    };
    const Result ta = call({"tar", "-cf", (actual / "bundle.tar").string(), "-C", actual.string(), "UniqVGPUGL.bundle"});
    const Result tb = call({"tar", "-cf", (base / "bundle.tar").string(), "-C", base.string(), "UniqVGPUGL.bundle"});
    if (ta.rc || tb.rc) { std::cerr << "tar setup failed\n"; return 2; }
    auto check = [&](const std::string& name, const fs::path& path) {
        const Result r = call({"python3", tool.string(), "-", "--gl", path.string()});
        const bool ok = r.rc == 0 && r.log.find(std::string(40, 'a') + " gl") != std::string::npos &&
                        r.log.find(std::string(40, 'b') + " gl") == std::string::npos;
        std::cout << (ok ? "PASS " : "FAIL ") << name << " rc=" << r.rc << '\n';
        if (ok) ++passed;
        else { ++failed; std::cout << r.log << '\n'; }
    };
    check("direct directory identity", actual / "UniqVGPUGL.bundle");
    check("symlink-parent directory identity", alias / ".." / "UniqVGPUGL.bundle");
    check("direct archive identity", actual / "bundle.tar");
    check("symlink-parent archive identity", alias / ".." / "bundle.tar");
    fs::remove_all(base);
    std::cout << "RESULT " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
