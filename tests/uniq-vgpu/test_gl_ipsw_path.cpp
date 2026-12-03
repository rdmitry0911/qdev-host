// SPDX-License-Identifier: GPL-2.0-or-later
// Native CLI test: an explicitly qualified ipsw path names the executed tool.
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {
constexpr const char* kTar = "/srv/project/apple-virgl-wt-cursor-frame0/evidence/runs/"
                             "hzbp-fwdcap-20261127/bundle/UniqVGPUGL.bundle.tar";
constexpr const char* kSha = "8c5ce2d182c77d2e89e2700eba70b542c5d756137545b5b4efc395a747aecb24";
std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}
void write_file(const std::string& path, const std::string& value, mode_t mode) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << value;
    if (!out || chmod(path.c_str(), mode) != 0) std::abort();
}
std::string tool_script(char digit) {
    return "#!/bin/sh\nprintf '\\tCDHash: " + std::string(64, digit) + " (computed)\\n'\n";
}
struct Result { int rc; std::string log; };
Result run(const std::vector<std::string>& command, const std::string& root, const std::string& log,
           const std::string& selected) {
    const pid_t pid = fork();
    if (pid < 0) return {-1, "fork failed"};
    if (pid == 0) {
        const int fd = open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd < 0 || dup2(fd, STDOUT_FILENO) < 0 || dup2(fd, STDERR_FILENO) < 0) _exit(125);
        close(fd);
        if (chdir(root.c_str()) != 0) _exit(125);
        setenv("IPSW", selected.c_str(), 1);
        setenv("PATH", (root + "/shadow:/usr/bin:/bin").c_str(), 1);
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
}

int main() {
    const char* configured_bin = std::getenv("UNIQVGPU_BIN_DIR");
    const std::string bin = std::filesystem::absolute(configured_bin ? configured_bin : "bin");
    const std::string packager = bin + "/uniq-vgpu-mkbundle";
    const char* tar_override = std::getenv("UNIQVGPU_GL_TAR");
    const std::string tar = tar_override ? tar_override : kTar;
    char tmp[] = "/tmp/gl-ipsw-path-XXXXXX";
    if (!mkdtemp(tmp)) return 2;
    const std::string root = tmp, installer = root + "/installer.sh";
    std::filesystem::create_directories(root + "/shadow");
    std::filesystem::create_directories(root + "/sub/child");
    write_file(root + "/ipsw", tool_script('a'), 0755);
    write_file(root + "/shadow/ipsw", tool_script('b'), 0755);
    write_file(root + "/sub/ipsw", tool_script('c'), 0755);
    write_file(root + "/not-executable", tool_script('a'), 0644);
    write_file(installer, "#!/bin/sh\nexit 0\n", 0755);
    if (symlink((root + "/sub/child").c_str(), (root + "/link").c_str()) != 0) return 2;
    struct Case { const char* name; std::string selected; char expected; };
    const std::vector<Case> cases = {
        {"absolute", root + "/ipsw", 'a'}, {"relative_slash", "./ipsw", 'a'},
        {"bare_filename", "ipsw", 'a'}, {"symlink_parent", "link/../ipsw", 'c'},
        {"missing", "missing-ipsw", 0}, {"not_executable", "not-executable", 0},
    };
    int passed = 0, failed = 0;
    for (const auto& item : cases) {
        const std::string output = root + "/package-" + item.name;
        const std::string log = root + "/" + item.name + ".log";
        const Result r = run({"python3", packager, output, "--name", "test", "--version", "1",
            "--gl-bundle", tar, "--gl-sha", kSha, "--gl-installer", installer}, root, log, item.selected);
        const std::string manifest = read_file(output + "/uniq-vgpu-bundle.json");
        const bool ok = item.expected ? (r.rc == 0 && manifest.find("\"cdhash\": \"" +
            std::string(40, item.expected) + "\"") != std::string::npos)
            : (r.rc != 0 && r.log.find("IPSW=") != std::string::npos && manifest.empty());
        std::cout << (ok ? "PASS " : "FAIL ") << item.name << " rc=" << r.rc << '\n';
        if (!ok) { ++failed; std::cout << "  " << r.log << '\n'; } else ++passed;
    }
    std::filesystem::remove_all(root);
    std::cout << "RESULT " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
