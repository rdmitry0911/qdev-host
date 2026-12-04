// SPDX-License-Identifier: GPL-2.0-or-later
// Native test of the production trust CLI's executable identity boundary.
#include <cerrno>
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
std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}
void write_file(const std::string& path, const std::string& value) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(value.data(), static_cast<std::streamsize>(value.size()));
    if (!out) std::abort();
}
std::string macho(bool valid_cpu) {
    std::string bytes(64, '\0');
    bytes[0] = static_cast<char>(0xcf); bytes[1] = static_cast<char>(0xfa);
    bytes[2] = static_cast<char>(0xed); bytes[3] = static_cast<char>(0xfe);
    bytes[4] = 7; bytes[7] = valid_cpu ? 1 : 0;  // x86_64 or unsupported 32-bit CPU
    bytes[12] = 6;  // MH_DYLIB
    bytes[32] = valid_cpu ? 'A' : 'B';
    return bytes;
}
int fake_ipsw(const char* executable) {
    const char* mode = std::getenv("UD1_SNAPSHOT_MODE");
    const char* original = std::getenv("UD1_SNAPSHOT_ORIGINAL");
    const char* replacement = std::getenv("UD1_SNAPSHOT_REPLACEMENT");
    const char* observed = std::getenv("UD1_SNAPSHOT_OBSERVED");
    if (!mode || !original || !replacement || !observed) return 64;
    if (std::string(mode) == "swap" && rename(replacement, original) != 0) return 65;
    const std::string bytes = read_file(executable);
    if (bytes.size() < 33) return 66;
    const bool qualified = bytes[32] == 'A';
    write_file(observed, qualified ? "qualified\n" : "replacement\n");
    std::cout << "\tCDHash: " << std::string(64, qualified ? 'a' : 'b') << " (computed)\n";
    return 0;
}
struct Result { int rc; std::string log; };
Result invoke(const std::string& tool, const std::string& output, const std::string& bundle,
              const std::string& log, const std::string& ipsw, const std::string& shim,
              const std::string& fault, const struct stat& identity, const std::string& mode,
              const std::string& original, const std::string& replacement, const std::string& observed) {
    const pid_t pid = fork();
    if (pid < 0) return {-1, "fork failed"};
    if (pid == 0) {
        const int fd = open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd < 0 || dup2(fd, STDOUT_FILENO) < 0 || dup2(fd, STDERR_FILENO) < 0) _exit(125);
        close(fd);
        setenv("IPSW", ipsw.c_str(), 1);
        setenv("PYTHONDONTWRITEBYTECODE", "1", 1);
        setenv("LD_PRELOAD", shim.c_str(), 1);
        setenv("UD1_IO_FAULT", fault.c_str(), 1);
        setenv("UD1_IO_DEV", std::to_string(static_cast<unsigned long long>(identity.st_dev)).c_str(), 1);
        setenv("UD1_IO_INO", std::to_string(static_cast<unsigned long long>(identity.st_ino)).c_str(), 1);
        setenv("UD1_SNAPSHOT_MODE", mode.c_str(), 1);
        setenv("UD1_SNAPSHOT_ORIGINAL", original.c_str(), 1);
        setenv("UD1_SNAPSHOT_REPLACEMENT", replacement.c_str(), 1);
        setenv("UD1_SNAPSHOT_OBSERVED", observed.c_str(), 1);
        execlp("python3", "python3", tool.c_str(), output.c_str(), "--gl", bundle.c_str(),
               static_cast<char*>(nullptr));
        _exit(126);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) if (errno != EINTR) return {-1, "waitpid failed"};
    return {WIFEXITED(status) ? WEXITSTATUS(status) : -1, read_file(log)};
}
}

int main(int argc, char** argv) {
    if (argc == 5 && std::string(argv[1]) == "macho" && std::string(argv[2]) == "info" &&
        std::string(argv[3]) == "--sig") return fake_ipsw(argv[4]);
    if (argc != 2) { std::cerr << "usage: test_gl_trust_snapshot FAULT_SHIM\n"; return 2; }
    char self[4096];
    const ssize_t len = readlink("/proc/self/exe", self, sizeof(self) - 1);
    if (len <= 0 || len >= static_cast<ssize_t>(sizeof(self) - 1)) return 2;
    self[len] = '\0';
    const char* configured_bin = std::getenv("UNIQVGPU_BIN_DIR");
    const std::string tool = std::string(configured_bin ? configured_bin : "bin") + "/uniq-vgpu-gl-trust";
    char tmp[] = "/tmp/gl-trust-snapshot-XXXXXX";
    if (!mkdtemp(tmp)) return 2;
    const std::string root = tmp, bundle = root + "/UniqVGPUGL.bundle";
    const std::string executable = bundle + "/Contents/MacOS/UniqVGPUGL";
    const std::string replacement = root + "/replacement", observed = root + "/observed";
    const std::string output = root + "/trust", log = root + "/cli.log";
    std::filesystem::create_directories(bundle + "/Contents/MacOS");
    int passed = 0, failed = 0;
    for (const std::string name : {"normal", "swap", "bad_header", "bad_header_close", "read", "read_close", "fstat", "close"}) {
        const bool bad_header = name == "bad_header" || name == "bad_header_close";
        write_file(executable, macho(!bad_header));
        write_file(replacement, macho(false));
        std::filesystem::remove(observed);
        write_file(output, "predecessor\n");
        struct stat identity{};
        if (stat(executable.c_str(), &identity) != 0) return 2;
        const std::string fault = name == "bad_header_close" ? "close" : name == "read_close" ? "read+close" :
                                  (name == "read" || name == "fstat" || name == "close") ? name : "";
        const Result r = invoke(tool, output, bundle, log, self, argv[1], fault, identity,
                                name == "swap" ? "swap" : "normal", executable, replacement, observed);
        bool ok;
        if (name == "normal" || name == "swap") {
            ok = r.rc == 0 && read_file(output).find(std::string(40, 'a') + " gl\n") != std::string::npos &&
                 read_file(observed) == "qualified\n" &&
                 (name != "swap" || read_file(executable) == macho(false));
        } else {
            ok = r.rc != 0 && read_file(output) == "predecessor\n" &&
                 r.log.find("Traceback") == std::string::npos &&
                 (!bad_header || r.log.find("cputype") != std::string::npos) &&
                 (fault.empty() || r.log.find("Input/output error") != std::string::npos) &&
                 (name != "read_close" || (r.log.find("No space left on device") != std::string::npos &&
                                            r.log.find("clos") != std::string::npos));
        }
        std::cout << (ok ? "PASS " : "FAIL ") << name << " rc=" << r.rc
                  << " observed=" << read_file(observed);
        if (!ok) { ++failed; std::cout << "  " << r.log << '\n'; } else ++passed;
    }
    // Both conditions are observed: refusal of the FIFO as an archive and an
    // error after closing its exact inode-scoped descriptor. Neither may hide
    // the other or change the predecessor trust file.
    const std::string fifo = root + "/stream.tar";
    if (mkfifo(fifo.c_str(), 0600) != 0) return 2;
    struct stat fifo_identity{};
    if (stat(fifo.c_str(), &fifo_identity) != 0) return 2;
    write_file(output, "predecessor\n");
    const Result fifo_close = invoke(tool, output, fifo, log, self, argv[1], "close", fifo_identity,
                                     "normal", executable, replacement, observed);
    const bool fifo_ok = fifo_close.rc != 0 && read_file(output) == "predecessor\n" &&
                         fifo_close.log.find("Traceback") == std::string::npos &&
                         fifo_close.log.find("archive is not a regular file") != std::string::npos &&
                         fifo_close.log.find("Input/output error") != std::string::npos;
    std::cout << (fifo_ok ? "PASS " : "FAIL ") << "nonregular_archive_close rc=" << fifo_close.rc << '\n';
    if (fifo_ok) ++passed;
    else { ++failed; std::cout << "  " << fifo_close.log << '\n'; }
    std::filesystem::remove_all(root);
    std::cout << "RESULT " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
