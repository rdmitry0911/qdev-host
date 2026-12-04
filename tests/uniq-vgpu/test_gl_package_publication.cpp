// SPDX-License-Identifier: GPL-2.0-or-later
// Native CLI test for preserving a complete GL package across refused updates.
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
struct Result { int rc; std::string log; bool fault_seen; };
Result run(const std::vector<std::string>& command, const std::string& log, const std::string& ipsw,
           const std::string& shim, bool fail_exchange, const std::string& cwd = "") {
    const pid_t pid = fork();
    if (pid < 0) return {-1, "fork failed", false};
    if (pid == 0) {
        const int fd = open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd < 0 || dup2(fd, STDOUT_FILENO) < 0 || dup2(fd, STDERR_FILENO) < 0) _exit(125);
        close(fd);
        if (!cwd.empty() && chdir(cwd.c_str()) != 0) _exit(125);
        setenv("IPSW", ipsw.c_str(), 1);
        setenv("PYTHONDONTWRITEBYTECODE", "1", 1);
        setenv("LD_PRELOAD", shim.c_str(), 1);
        setenv("UD1_RENAME_EIO", fail_exchange ? "1" : "0", 1);
        setenv("UD1_RENAME_SEEN", (log + ".rename").c_str(), 1);
        std::vector<char*> args;
        for (const auto& arg : command) args.push_back(const_cast<char*>(arg.c_str()));
        args.push_back(nullptr);
        execvp(args[0], args.data());
        _exit(126);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) if (errno != EINTR) return {-1, "waitpid failed", false};
    return {WIFEXITED(status) ? WEXITSTATUS(status) : -1, read_file(log),
            read_file(log + ".rename") == "seen\n"};
}
std::map<std::string, std::string> tree(const std::string& root) {
    std::map<std::string, std::string> result;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(root)) {
        const auto relative = std::filesystem::relative(entry.path(), root).string();
        if (entry.is_directory()) result[relative] = "directory";
        else if (entry.is_regular_file()) result[relative] = "file:" + read_file(entry.path());
        else result[relative] = "other";
    }
    return result;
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
    if (argc != 2) { std::cerr << "usage: test_gl_package_publication EXCHANGE_FAULT_SHIM\n"; return 2; }
    const std::string shim = argv[1];
    char self[4096];
    const ssize_t len = readlink("/proc/self/exe", self, sizeof(self) - 1);
    if (len <= 0 || len >= static_cast<ssize_t>(sizeof(self) - 1)) return 2;
    self[len] = '\0';
    const char* configured_bin = std::getenv("UNIQVGPU_BIN_DIR");
    const std::string bin = std::filesystem::absolute(configured_bin ? configured_bin : "bin");
    const std::string packager = bin + "/uniq-vgpu-mkbundle";
    char tmp[] = "/tmp/gl-package-publication-XXXXXX";
    if (!mkdtemp(tmp)) return 2;
    const std::string root = tmp, installer = root + "/installer.sh", trust_a = root + "/trust-a",
                      trust_both = root + "/trust-both";
    write_file(installer, "#!/bin/sh\nexit 0\n");
    write_file(trust_a, std::string(40, 'a') + " gl\n");
    write_file(trust_both, std::string(40, 'a') + " gl\n" + std::string(40, 'b') + " gl\n");
    std::vector<std::string> bundles, shas;
    int n = 0, passed = 0, failed = 0;
    auto execute = [&](const std::vector<std::string>& command, const std::string& cwd = "", bool fail = false) {
        return run(command, root + "/call-" + std::to_string(++n) + ".log", self, shim, fail, cwd);
    };
    for (const char marker : {'A', 'B'}) {
        const std::string bundle = root + "/" + marker + "/UniqVGPUGL.bundle";
        std::filesystem::create_directories(bundle + "/Contents/MacOS");
        const std::string executable = bundle + "/Contents/MacOS/UniqVGPUGL";
        write_file(executable, macho(marker));
        const Result digest = execute({"sha256sum", executable});
        if (digest.rc != 0 || digest.log.size() < 64) return 2;
        bundles.push_back(bundle); shas.push_back(digest.log.substr(0, 64));
    }
    auto pack = [&](const std::string& out, int which, const std::string& trust, bool missing_extra = false,
                    bool fail_exchange = false) {
        std::vector<std::string> command{"python3", packager, out, "--name", "test", "--version", "1",
            "--gl-bundle", bundles[which], "--gl-sha", shas[which], "--gl-installer", installer,
            "--gl-trust", trust};
        if (missing_extra) { command.push_back("--extra"); command.push_back("metadata/missing=" + root + "/missing"); }
        return execute(command, "", fail_exchange);
    };
    auto check = [&](const std::string& name, bool ok, const Result& result) {
        std::cout << (ok ? "PASS " : "FAIL ") << name << " rc=" << result.rc << '\n';
        if (ok) ++passed;
        else { ++failed; std::cout << "  " << result.log << '\n'; }
    };
    for (const std::string kind : {"untrusted", "missing_extra", "exchange_error", "success"}) {
        const std::string out = root + "/out-" + kind;
        std::filesystem::create_directories(out);
        write_file(out + "/preserved.txt", "keep-me\n");
        const Result initial = pack(out, 0, trust_a);
        const Result sums_before = execute({"sha256sum", "-c", "SHA256SUMS"}, out);
        const bool initial_ok = initial.rc == 0 && sums_before.rc == 0 &&
            read_file(out + "/uniq-vgpu-bundle.json").find(std::string(40, 'a')) != std::string::npos;
        check(kind + " initial package", initial_ok, initial);
        if (!initial_ok) continue;
        const auto before = tree(out);
        const Result next = pack(out, 1, kind == "untrusted" ? trust_a : trust_both, kind == "missing_extra",
                                 kind == "exchange_error");
        if (kind == "success") {
            const Result sums_after = execute({"sha256sum", "-c", "SHA256SUMS"}, out);
            check("trusted replacement", next.rc == 0 && sums_after.rc == 0 &&
                  read_file(out + "/uniq-vgpu-bundle.json").find(std::string(40, 'b')) != std::string::npos &&
                  read_file(out + "/preserved.txt") == "keep-me\n", next);
        } else {
            check(kind + " refusal preserves package", next.rc != 0 && tree(out) == before &&
                  (kind != "exchange_error" || next.fault_seen), next);
        }
    }
    // The existing CLI accepts "." as its output.  Keep the calling process
    // in that directory across a replacement: changing the named directory's
    // inode would otherwise leave its working directory behind.
    const std::string dot_out = root + "/out-dot";
    std::filesystem::create_directories(dot_out);
    const int original_cwd = open(".", O_RDONLY | O_DIRECTORY);
    if (original_cwd < 0 || chdir(dot_out.c_str()) != 0) return 2;
    const Result dot_initial = pack(".", 0, trust_a);
    const Result dot_replace = pack(".", 1, trust_both);
    const Result dot_sums = execute({"sha256sum", "-c", "SHA256SUMS"}, ".");
    struct stat dot_stat{}, named_stat{};
    const bool dot_same = stat(".", &dot_stat) == 0 && stat(dot_out.c_str(), &named_stat) == 0 &&
                          dot_stat.st_dev == named_stat.st_dev && dot_stat.st_ino == named_stat.st_ino;
    check("current-directory update keeps output reachable", dot_initial.rc == 0 && dot_replace.rc == 0 &&
          dot_sums.rc == 0 && dot_same &&
          read_file("uniq-vgpu-bundle.json").find(std::string(40, 'b')) != std::string::npos, dot_replace);
    if (fchdir(original_cwd) != 0 || close(original_cwd) != 0) return 2;
    const std::string fresh = root + "/out-fresh-error";
    const Result fresh_error = pack(fresh, 0, trust_a, false, true);
    check("fresh publication error leaves no output", fresh_error.rc != 0 && fresh_error.fault_seen &&
          !std::filesystem::exists(fresh), fresh_error);
    std::filesystem::remove_all(root);
    std::cout << "RESULT " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
