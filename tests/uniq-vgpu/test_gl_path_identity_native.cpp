// SPDX-License-Identifier: GPL-2.0-or-later
// Production CLI path-identity contract. The same binary is an ipsw-output
// double; the kernel resolves every path, and the fixture marker selects a row.
#include <cerrno>
#include <cstdlib>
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
std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}
void write_file(const std::string& path, const std::string& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!out) std::abort();
}
struct Result { int rc; std::string log; };
Result run(const std::vector<std::string>& command, const std::string& log, const std::string& ipsw) {
    const pid_t pid = fork();
    if (pid < 0) return {-1, "fork failed"};
    if (pid == 0) {
        const int fd = open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd < 0 || dup2(fd, STDOUT_FILENO) < 0 || dup2(fd, STDERR_FILENO) < 0) _exit(125);
        close(fd);
        setenv("IPSW", ipsw.c_str(), 1);
        setenv("PYTHONDONTWRITEBYTECODE", "1", 1);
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
std::string macho(char marker) {
    std::string data(32, '\0');
    data[0] = static_cast<char>(0xcf); data[1] = static_cast<char>(0xfa);
    data[2] = static_cast<char>(0xed); data[3] = static_cast<char>(0xfe);
    data[4] = 7; data[7] = 1; data[12] = 8; // x86_64, MH_BUNDLE
    data.push_back(marker);
    return data;
}
}

int main(int argc, char** argv) {
    if (argc == 5 && std::string(argv[1]) == "macho" && std::string(argv[2]) == "info" &&
        std::string(argv[3]) == "--sig") {
        const std::string input = read_file(argv[4]);
        if (input.empty() || (input.back() != 'A' && input.back() != 'B')) return 64;
        std::cout << "CDHash: " << std::string(40, input.back() == 'A' ? 'a' : 'b') << '\n';
        return 0;
    }
    char self[4096];
    const ssize_t len = readlink("/proc/self/exe", self, sizeof(self) - 1);
    if (len <= 0 || len >= static_cast<ssize_t>(sizeof(self) - 1)) return 2;
    self[len] = '\0';
    const char* configured_bin = std::getenv("UNIQVGPU_BIN_DIR");
    const std::string bin = std::filesystem::absolute(configured_bin ? configured_bin : "bin");
    const std::string writer = bin + "/uniq-vgpu-gl-trust", packager = bin + "/uniq-vgpu-mkbundle";
    char tmp[] = "/tmp/gl-path-native-XXXXXX";
    if (!mkdtemp(tmp)) return 2;
    const std::string root = tmp, physical = root + "/physical", route = root + "/route";
    std::filesystem::create_directories(physical + "/child");
    if (symlink((physical + "/child").c_str(), route.c_str()) != 0) return 2;
    for (const auto& [base, marker] : std::vector<std::pair<std::string, char>>{{physical, 'A'}, {root, 'B'}}) {
        const std::string bundle = base + "/UniqVGPUGL.bundle";
        std::filesystem::create_directories(bundle + "/Contents/MacOS");
        write_file(bundle + "/Contents/MacOS/UniqVGPUGL", macho(marker));
        const Result tar = run({"tar", "-cf", base + "/gl.tar", "-C", base, "UniqVGPUGL.bundle"}, root + "/tar.log", self);
        if (tar.rc != 0) { std::cerr << tar.log; return 2; }
    }
    int n = 0, passed = 0, failed = 0;
    auto execute = [&](const std::vector<std::string>& args) { return run(args, root + "/call-" + std::to_string(++n) + ".log", self); };
    auto check = [&](const std::string& name, bool ok, const Result& r) {
        std::cout << (ok ? "PASS " : "FAIL ") << name << " rc=" << r.rc << '\n';
        if (ok) ++passed; else { ++failed; std::cout << "  " << r.log << '\n'; }
    };
    const std::string exe = physical + "/UniqVGPUGL.bundle/Contents/MacOS/UniqVGPUGL";
    const Result digest = execute({"sha256sum", exe});
    if (digest.rc != 0 || digest.log.size() < 64) return 2;
    const std::string sha = digest.log.substr(0, 64), installer = root + "/installer.sh";
    write_file(installer, "#!/bin/sh\nexit 0\n");
    const auto test_input = [&](const std::string& name, const std::string& input) {
        const std::string trust = root + "/trust-" + name, package = root + "/package-" + name;
        const Result w = execute({"python3", writer, trust, "--gl", input});
        check("writer " + name, w.rc == 0 && read_file(trust).find(std::string(40, 'a') + " gl\n") != std::string::npos, w);
        const Result p = execute({"python3", packager, package, "--name", "test", "--version", "1", "--gl-bundle", input,
                                  "--gl-sha", sha, "--gl-installer", installer});
        check("packager " + name, p.rc == 0 && read_file(package + "/uniq-vgpu-bundle.json").find(std::string(40, 'a')) != std::string::npos, p);
    };
    test_input("directory", route + "/../UniqVGPUGL.bundle");
    test_input("archive", route + "/../gl.tar");
    const Result p = execute({"python3", packager, route + "/../package-output", "--name", "test", "--version", "1",
                              "--gl-bundle", physical + "/UniqVGPUGL.bundle", "--gl-sha", sha, "--gl-installer", installer});
    check("packager output directory", p.rc == 0 && std::filesystem::is_regular_file(physical + "/package-output/uniq-vgpu-bundle.json") &&
          !std::filesystem::exists(root + "/package-output"), p);
    std::filesystem::remove_all(root);
    std::cout << "RESULT " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
