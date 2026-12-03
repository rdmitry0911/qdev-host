// SPDX-License-Identifier: GPL-2.0-or-later
// Native CLI test: the packager loads reviewed helper source without a bytecode cache.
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
constexpr const char* kPin = "8f1864f5bba88c957318c72577d36013c8aadfb2";
std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}
void write_file(const std::string& path, const std::string& value) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << value;
    if (!out) std::abort();
}
struct Result { int rc; std::string log; };
Result run(const std::vector<std::string>& command, const std::string& log) {
    const pid_t pid = fork();
    if (pid < 0) return {-1, "fork failed"};
    if (pid == 0) {
        const int fd = open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd < 0 || dup2(fd, STDOUT_FILENO) < 0 || dup2(fd, STDERR_FILENO) < 0) _exit(125);
        close(fd);
        unsetenv("PYTHONDONTWRITEBYTECODE");
        unsetenv("PYTHONPYCACHEPREFIX");
        setenv("IPSW", "/home/dima/bin/ipsw", 1);
        setenv("PATH", "/usr/bin:/bin", 1);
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
    const std::filesystem::path source_bin = std::filesystem::absolute(configured_bin ? configured_bin : "bin");
    const std::string source_repo = source_bin.parent_path();
    const char* tar_override = std::getenv("UNIQVGPU_GL_TAR");
    const std::string tar = tar_override ? tar_override : kTar;
    char tmp[] = "/tmp/gl-source-cache-XXXXXX";
    if (!mkdtemp(tmp)) return 2;
    const std::string root = tmp, installer = root + "/installer.sh";
    write_file(installer, "#!/bin/sh\nexit 0\n");
    int n = 0, passed = 0, failed = 0;
    auto execute = [&](const std::vector<std::string>& command) {
        return run(command, root + "/call-" + std::to_string(++n) + ".log");
    };
    auto check = [&](const std::string& name, bool ok, const Result& result) {
        std::cout << (ok ? "PASS " : "FAIL ") << name << " rc=" << result.rc << '\n';
        if (ok) ++passed;
        else { ++failed; std::cout << "  " << result.log << '\n'; }
    };
    const Result tracked = execute({"git", "-C", source_repo, "ls-files", "--", "bin/__pycache__/"});
    check("no tracked helper bytecode", tracked.rc == 0 && tracked.log.empty(), tracked);

    for (const std::string kind : {"clean", "poisoned"}) {
        const std::string bindir = root + "/" + kind + "/bin", out = root + "/package-" + kind;
        std::filesystem::create_directories(bindir);
        std::filesystem::copy_file(source_bin / "uniq-vgpu-mkbundle", bindir + "/uniq-vgpu-mkbundle");
        std::filesystem::copy_file(source_bin / "uniq-vgpu-gl-trust", bindir + "/uniq-vgpu-gl-trust");
        const std::string helper = bindir + "/uniq-vgpu-gl-trust", original = read_file(helper);
        std::string cache, cache_before;
        if (kind == "poisoned") {
            const std::string setup =
                "import importlib.util, importlib._bootstrap_external as e, os, sys\n"
                "p=sys.argv[1]; s=os.stat(p); c=compile(\"raise RuntimeError('STALE_CACHE_EXECUTED')\",p,'exec')\n"
                "q=importlib.util.cache_from_source(p); os.makedirs(os.path.dirname(q),exist_ok=True)\n"
                "open(q,'wb').write(e._code_to_timestamp_pyc(c,int(s.st_mtime),s.st_size)); print(q)\n";
            const Result prepared = execute({"python3", "-c", setup, helper});
            if (prepared.rc != 0 || prepared.log.empty()) { std::cerr << prepared.log; return 2; }
            cache = prepared.log.substr(0, prepared.log.find('\n'));
            cache_before = read_file(cache);
            if (cache_before.empty()) return 2;
        }
        const Result r = execute({"python3", bindir + "/uniq-vgpu-mkbundle", out, "--name", "test",
            "--version", "1", "--gl-bundle", tar, "--gl-sha", kSha, "--gl-installer", installer});
        const std::string manifest = read_file(out + "/uniq-vgpu-bundle.json");
        const bool produced = r.rc == 0 && manifest.find(std::string("\"cdhash\": \"") + kPin + "\"") != std::string::npos;
        const bool cache_ok = kind == "clean" ? !std::filesystem::exists(bindir + "/__pycache__")
            : read_file(cache) == cache_before;
        check(kind + " uses source without changing cache", produced && cache_ok && read_file(helper) == original, r);
    }
    std::filesystem::remove_all(root);
    std::cout << "RESULT " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
