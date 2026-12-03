// SPDX-License-Identifier: GPL-2.0-or-later
// Native test of production CLI refusals and the pinned QMetal loader oracle.
#include <chrono>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {
constexpr const char* kPin = "8f1864f5bba88c957318c72577d36013c8aadfb2";
constexpr const char* kExeSha = "8c5ce2d182c77d2e89e2700eba70b542c5d756137545b5b4efc395a747aecb24";
constexpr const char* kTar = "/srv/project/apple-virgl-wt-cursor-frame0/evidence/runs/"
                             "hzbp-fwdcap-20261127/bundle/UniqVGPUGL.bundle.tar";

struct Result { int rc; bool timed_out; std::string log; };

std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

void write_file(const std::string& path, const std::string& value) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << value;
    if (!out) std::abort();
}

Result run(const std::vector<std::string>& command, const std::string& log,
           const std::string& shim, const std::string& fault,
           const struct stat& identity, int limit_ms = 5000) {
    const pid_t pid = fork();
    if (pid < 0) return {-1, false, "fork failed"};
    if (pid == 0) {
        const int fd = open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd < 0 || dup2(fd, STDOUT_FILENO) < 0 || dup2(fd, STDERR_FILENO) < 0) _exit(125);
        close(fd);
        setenv("LD_PRELOAD", shim.c_str(), 1);
        setenv("UD1_IO_FAULT", fault.c_str(), 1);
        setenv("UD1_IO_DEV", std::to_string(static_cast<unsigned long long>(identity.st_dev)).c_str(), 1);
        setenv("UD1_IO_INO", std::to_string(static_cast<unsigned long long>(identity.st_ino)).c_str(), 1);
        setenv("PYTHONDONTWRITEBYTECODE", "1", 1);
        setenv("IPSW", "/home/dima/bin/ipsw", 1);
        std::vector<char*> args;
        for (const auto& arg : command) args.push_back(const_cast<char*>(arg.c_str()));
        args.push_back(nullptr);
        execvp(args[0], args.data());
        _exit(126);
    }
    int status = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(limit_ms);
    for (;;) {
        const pid_t result = waitpid(pid, &status, WNOHANG);
        if (result == pid) return {WIFEXITED(status) ? WEXITSTATUS(status) : -1, false, read_file(log)};
        if (result < 0 && errno != EINTR) return {-1, false, "waitpid failed"};
        if (std::chrono::steady_clock::now() >= deadline) {
            kill(pid, SIGKILL);  // the tested FIFO open occurs before any helper is started
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
            return {-1, true, read_file(log)};
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

bool typed_refusal(const Result& r, const std::string& name, const std::string& reason = "Input/output error") {
    return !r.timed_out && r.rc != 0 && r.log.find("Traceback") == std::string::npos &&
           r.log.find(name) != std::string::npos && r.log.find(reason) != std::string::npos;
}
}

int main(int argc, char** argv) {
    if (argc != 3) { std::cerr << "usage: test_gl_trust_io SHIM QMETAL_ORACLE\n"; return 2; }
    const std::string shim = argv[1], oracle = argv[2];
    const char* configured_bin = std::getenv("UNIQVGPU_BIN_DIR");
    const std::string bin = configured_bin ? configured_bin : "bin";
    const std::string writer = bin + "/uniq-vgpu-gl-trust";
    const std::string packager = bin + "/uniq-vgpu-mkbundle";
    const char* tar_override = std::getenv("UNIQVGPU_GL_TAR");
    const std::string tar = tar_override ? tar_override : kTar;
    char tmp[] = "/tmp/gl-trust-io-XXXXXX";
    if (!mkdtemp(tmp)) return 2;
    const std::string root = tmp, trust = root + "/trust.txt", installer = root + "/installer.sh";
    write_file(trust, std::string(kPin) + " gl\n");
    write_file(installer, "#!/bin/sh\nexit 0\n");
    struct stat identity{};
    if (stat(trust.c_str(), &identity) != 0) return 2;
    int passed = 0, failed = 0, n = 0;
    auto check = [&](const std::string& name, bool ok, const Result& result) {
        std::cout << (ok ? "PASS " : "FAIL ") << name << " rc=" << result.rc
                  << " timeout=" << result.timed_out << '\n';
        if (ok) ++passed;
        else { ++failed; std::cout << "  " << result.log << '\n'; }
    };
    auto execute_at = [&](const std::vector<std::string>& command, const std::string& fault,
                          const struct stat& selected) {
        return run(command, root + "/call-" + std::to_string(++n) + ".log", shim, fault, selected);
    };
    auto execute = [&](const std::vector<std::string>& command, const std::string& fault = "") {
        return execute_at(command, fault, identity);
    };
    const auto pack = [&](const std::string& out, const std::string& gl, bool with_trust) {
        std::vector<std::string> args{"python3", packager, out, "--name", "test", "--version", "1",
            "--gl-bundle", gl, "--gl-sha", kExeSha, "--gl-installer", installer};
        if (with_trust) { args.push_back("--gl-trust"); args.push_back(trust); }
        return args;
    };

    auto oracle_ok = execute({oracle, trust});
    check("oracle regular control", oracle_ok.rc == 0 && oracle_ok.log.find("\tOK\t1\t") != std::string::npos,
          oracle_ok);
    auto check_ok = execute({"python3", writer, trust, "--check"});
    check("writer check regular control", check_ok.rc == 0 && check_ok.log.find("1 row(s) OK") != std::string::npos,
          check_ok);
    auto package_ok = execute(pack(root + "/package-ok", tar, true));
    check("packager trust regular control", package_ok.rc == 0 &&
          std::filesystem::is_regular_file(root + "/package-ok/uniq-vgpu-bundle.json"), package_ok);

    for (const std::string fault : {"fstat", "read", "negative_size"}) {
        const std::string reason = fault == "negative_size" ? "larger than 64 KiB" : "Input/output error";
        const auto ref = execute({oracle, trust}, fault);
        check("oracle " + fault + " refused", ref.rc == 0 && ref.log.find("\tREFUSED\t") != std::string::npos &&
              ref.log.find(reason) != std::string::npos, ref);
        const auto checked = execute({"python3", writer, trust, "--check"}, fault);
        check("writer check " + fault, typed_refusal(checked, trust, reason), checked);
        const std::string out = root + "/out-" + fault;
        write_file(out, "predecessor\n");
        const auto kept = execute({"python3", writer, out, "--keep", trust}, fault);
        check("writer keep " + fault, typed_refusal(kept, trust, reason) &&
              read_file(out) == "predecessor\n", kept);
        const auto packaged = execute(pack(root + "/package-" + fault, tar, true), fault);
        check("packager trust " + fault, typed_refusal(packaged, "--gl-trust", reason) &&
              !std::filesystem::exists(root + "/package-" + fault + "/uniq-vgpu-bundle.json"), packaged);
    }

    const auto oracle_close = execute({oracle, trust}, "close");
    check("oracle ignores trust close error", oracle_close.rc == 0 &&
          oracle_close.log.find("\tOK\t1\t") != std::string::npos, oracle_close);
    const auto check_close = execute({"python3", writer, trust, "--check"}, "close");
    check("writer check ignores trust close error", check_close.rc == 0 &&
          check_close.log.find("1 row(s) OK") != std::string::npos, check_close);
    const std::string close_out = root + "/out-close";
    write_file(close_out, "predecessor\n");
    const auto keep_close = execute({"python3", writer, close_out, "--keep", trust}, "close");
    check("writer keep ignores trust close error", keep_close.rc == 0 &&
          read_file(close_out).find(std::string(kPin) + " gl\n") != std::string::npos, keep_close);
    const auto package_close = execute(pack(root + "/package-close", tar, true), "close");
    check("packager ignores trust close error", package_close.rc == 0 &&
          std::filesystem::is_regular_file(root + "/package-close/uniq-vgpu-bundle.json"), package_close);

    struct stat tar_identity{};
    if (stat(tar.c_str(), &tar_identity) != 0) return 2;
    for (const std::string fault : {"fstat", "read", "close"}) {
        const std::string out = root + "/archive-" + fault;
        write_file(out, "predecessor\n");
        const auto written = execute_at({"python3", writer, out, "--gl", tar}, fault, tar_identity);
        check("writer archive " + fault + " EIO", typed_refusal(written, tar) &&
              read_file(out) == "predecessor\n", written);
        const auto packaged = execute_at(pack(root + "/archive-package-" + fault, tar, false), fault, tar_identity);
        check("packager archive " + fault + " EIO", typed_refusal(packaged, "--gl-bundle") &&
              !std::filesystem::exists(root + "/archive-package-" + fault + "/uniq-vgpu-bundle.json"), packaged);
    }

    const std::string missing = root + "/absent.tar";
    const std::string missing_out = root + "/out-missing";
    write_file(missing_out, "predecessor\n");
    const auto writer_missing = execute({"python3", writer, missing_out, "--gl", missing});
    check("writer rejects absent archive", !writer_missing.timed_out && writer_missing.rc != 0 &&
          writer_missing.log.find("Traceback") == std::string::npos &&
          writer_missing.log.find(missing) != std::string::npos && read_file(missing_out) == "predecessor\n",
          writer_missing);
    const auto package_missing = execute(pack(root + "/package-missing", missing, false));
    check("packager rejects absent archive", !package_missing.timed_out && package_missing.rc != 0 &&
          package_missing.log.find("Traceback") == std::string::npos &&
          package_missing.log.find("--gl-bundle") != std::string::npos &&
          !std::filesystem::exists(root + "/package-missing/uniq-vgpu-bundle.json"), package_missing);

    const std::string fifo = root + "/stream.tar";
    if (mkfifo(fifo.c_str(), 0600) != 0) return 2;
    const std::string out = root + "/out-fifo";
    write_file(out, "predecessor\n");
    const auto writer_fifo = execute({"python3", writer, out, "--gl", fifo});
    check("writer rejects FIFO archive promptly", !writer_fifo.timed_out && writer_fifo.rc != 0 &&
          writer_fifo.log.find("Traceback") == std::string::npos && read_file(out) == "predecessor\n", writer_fifo);
    const auto package_fifo = execute(pack(root + "/package-fifo", fifo, false));
    check("packager rejects FIFO archive promptly", !package_fifo.timed_out && package_fifo.rc != 0 &&
          package_fifo.log.find("Traceback") == std::string::npos &&
          !std::filesystem::exists(root + "/package-fifo/uniq-vgpu-bundle.json"), package_fifo);

    std::filesystem::remove_all(root);
    std::cout << "RESULT " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
