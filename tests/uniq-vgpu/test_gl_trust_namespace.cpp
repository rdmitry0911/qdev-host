// SPDX-License-Identifier: GPL-2.0-or-later
// Native test of bundle namespace admission against the production CLIs and GNU tar.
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
#include <vector>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {
const std::string kExe = "UniqVGPUGL.bundle/Contents/MacOS/UniqVGPUGL";
struct Result { int rc; std::string log; };

std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}
void write_file(const std::string& path, const std::string& value) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(value.data(), static_cast<std::streamsize>(value.size()));
    if (!out) std::abort();
}
std::string macho() {
    std::string bytes(64, '\0');
    bytes[0] = static_cast<char>(0xcf); bytes[1] = static_cast<char>(0xfa);
    bytes[2] = static_cast<char>(0xed); bytes[3] = static_cast<char>(0xfe);
    bytes[4] = 7; bytes[7] = 1; bytes[12] = 6;
    return bytes;
}
void tar_member(std::ofstream& out, const std::string& name, const std::string& data) {
    if (name.size() >= 100 || data.size() > 077777777777ULL) std::abort();
    std::array<char, 512> h{};
    std::memcpy(h.data(), name.data(), name.size());
    std::snprintf(h.data() + 100, 8, "%07o", 0644);
    std::snprintf(h.data() + 108, 8, "%07o", 0);
    std::snprintf(h.data() + 116, 8, "%07o", 0);
    std::snprintf(h.data() + 124, 12, "%011llo", static_cast<unsigned long long>(data.size()));
    std::snprintf(h.data() + 136, 12, "%011o", 0);
    std::memset(h.data() + 148, ' ', 8);
    h[156] = '0';
    std::memcpy(h.data() + 257, "ustar", 5);
    h[263] = '0'; h[264] = '0';
    unsigned sum = 0;
    for (const unsigned char c : h) sum += c;
    std::snprintf(h.data() + 148, 8, "%06o", sum);
    h[154] = '\0'; h[155] = ' ';
    out.write(h.data(), h.size());
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    const std::array<char, 512> zero{};
    const size_t padding = (512 - data.size() % 512) % 512;
    out.write(zero.data(), static_cast<std::streamsize>(padding));
}
void make_tar(const std::string& path, const std::string& kind) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (kind == "ancestor_first") tar_member(out, "UniqVGPUGL.bundle/Contents", "x");
    tar_member(out, kind == "parent_component" ?
        "UniqVGPUGL.bundle/Contents/../Contents/MacOS/UniqVGPUGL" : kExe, macho());
    if (kind == "ancestor_last") tar_member(out, "UniqVGPUGL.bundle/Contents", "x");
    const std::array<char, 1024> zeros{};
    out.write(zeros.data(), zeros.size());
    if (!out) std::abort();
}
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
}

int main(int argc, char** argv) {
    if (argc == 5 && std::string(argv[1]) == "macho" && std::string(argv[2]) == "info" &&
        std::string(argv[3]) == "--sig") {
        std::cout << "\tCDHash: " << std::string(64, 'a') << " (computed)\n";
        return 0;
    }
    char self[4096];
    const ssize_t len = readlink("/proc/self/exe", self, sizeof(self) - 1);
    if (len <= 0 || len >= static_cast<ssize_t>(sizeof(self) - 1)) return 2;
    self[len] = '\0';
    const char* configured_bin = std::getenv("UNIQVGPU_BIN_DIR");
    const std::string bin = configured_bin ? configured_bin : "bin";
    const std::string writer = bin + "/uniq-vgpu-gl-trust", packager = bin + "/uniq-vgpu-mkbundle";
    char tmp[] = "/tmp/gl-trust-namespace-XXXXXX";
    if (!mkdtemp(tmp)) return 2;
    const std::string root = tmp, installer = root + "/installer.sh", fixture = root + "/fixture-exe";
    write_file(installer, "#!/bin/sh\nexit 0\n");
    write_file(fixture, macho());
    int n = 0, passed = 0, failed = 0;
    auto execute = [&](const std::vector<std::string>& command) {
        return run(command, root + "/call-" + std::to_string(++n) + ".log", self);
    };
    auto check = [&](const std::string& name, bool ok, const Result& result) {
        std::cout << (ok ? "PASS " : "FAIL ") << name << " rc=" << result.rc << '\n';
        if (ok) ++passed;
        else { ++failed; std::cout << "  " << result.log << '\n'; }
    };
    const Result digest = execute({"sha256sum", fixture});
    if (digest.rc != 0 || digest.log.size() < 64) return 2;
    const std::string sha = digest.log.substr(0, 64);
    const auto exercise = [&](const std::string& tag, const std::string& input, bool accepted) {
        const std::string out = root + "/trust-" + tag, package = root + "/package-" + tag;
        write_file(out, "predecessor\n");
        const Result w = execute({"python3", writer, out, "--gl", input});
        const bool writer_ok = accepted ? (w.rc == 0 && read_file(out).find(std::string(40, 'a') + " gl\n") != std::string::npos)
            : (w.rc != 0 && w.log.find("Traceback") == std::string::npos && read_file(out) == "predecessor\n");
        check("writer " + tag, writer_ok, w);
        const Result p = execute({"python3", packager, package, "--name", "test", "--version", "1",
            "--gl-bundle", input, "--gl-sha", sha, "--gl-installer", installer});
        const bool package_ok = accepted ? (p.rc == 0 && std::filesystem::is_regular_file(package + "/uniq-vgpu-bundle.json"))
            : (p.rc != 0 && p.log.find("Traceback") == std::string::npos &&
               p.log.find("--gl-bundle refused") != std::string::npos &&
               !std::filesystem::exists(package + "/uniq-vgpu-bundle.json"));
        check("packager " + tag, package_ok, p);
    };

    for (const std::string kind : {"valid", "parent_component", "ancestor_first", "ancestor_last"}) {
        const std::string tar = root + "/" + kind + ".tar", extract = root + "/extract-" + kind;
        make_tar(tar, kind);
        std::filesystem::create_directories(extract);
        const Result staging = execute({"tar", "-xf", tar, "-C", extract});
        check("GNU tar " + kind, kind == "valid" ? staging.rc == 0 : staging.rc != 0, staging);
        exercise(kind, tar, kind == "valid");
    }

    const std::string bundle = root + "/regular/UniqVGPUGL.bundle";
    std::filesystem::create_directories(bundle + "/Contents/MacOS");
    write_file(bundle + "/Contents/MacOS/UniqVGPUGL", macho());
    exercise("valid_directory", bundle, true);
    std::filesystem::create_directories(root + "/linked");
    const std::string link = root + "/linked/UniqVGPUGL.bundle";
    if (symlink(bundle.c_str(), link.c_str()) != 0) return 2;
    exercise("symlink_root", link, false);

    std::filesystem::create_directories(bundle + "/Contents/Resources");
    const std::string fifo = bundle + "/Contents/Resources/stream";
    if (mkfifo(fifo.c_str(), 0600) != 0) return 2;
    exercise("fifo_member", bundle, false);
    if (unlink(fifo.c_str()) != 0) return 2;

    const std::string unreadable = bundle + "/Contents/Resources/unreadable";
    std::filesystem::create_directories(unreadable);
    if (chmod(unreadable.c_str(), 0) != 0 || access(unreadable.c_str(), R_OK | X_OK) == 0) return 2;
    exercise("unreadable_subtree", bundle, false);
    if (chmod(unreadable.c_str(), 0700) != 0) return 2;
    std::filesystem::remove_all(root);
    std::cout << "RESULT " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
