// SPDX-License-Identifier: GPL-2.0-or-later
// Native CLI checks of local trust-field handling, using the exact pinned
// AppleVirgl UQTL property decoder as the row oracle. ioreg is a scoped double;
// service association, consumed generation and guest/GPU behavior are not tested.
#include <cerrno>
#include <cstdint>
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
#include "avgl_host_profile.h"

namespace fs = std::filesystem;
namespace {
std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}
struct Result { int rc; std::string log; std::string calls; };
Result run(const std::vector<std::string>& command, const fs::path& log, const fs::path& calls,
           const std::map<std::string, std::string>& env) {
    const pid_t pid = fork();
    if (pid < 0) return {-1, "fork failed", {}};
    if (pid == 0) {
        const int fd = open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd < 0 || dup2(fd, STDOUT_FILENO) < 0 || dup2(fd, STDERR_FILENO) < 0) _exit(125);
        close(fd);
        unsetenv("FAKE_GL_FAIL"); unsetenv("FAKE_GL_FAIL_AFTER_FLIP"); unsetenv("FAKE_GL_DIE_AFTER_FLIP");
        unsetenv("UNIQVGPU_GL_TRUST");
        for (const auto& pair : env) setenv(pair.first.c_str(), pair.second.c_str(), 1);
        std::vector<char*> args;
        for (const auto& arg : command) args.push_back(const_cast<char*>(arg.c_str()));
        args.push_back(nullptr);
        execvp(args[0], args.data());
        _exit(126);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) if (errno != EINTR) return {-1, "waitpid failed", {}};
    return {WIFEXITED(status) ? WEXITSTATUS(status) : -1, read_file(log), read_file(calls)};
}
}

int main() {
    int passed = 0, failed = 0, serial = 0;
    auto check = [&](const std::string& name, bool ok, const Result& result) {
        std::cout << (ok ? "PASS " : "FAIL ") << name << " rc=" << result.rc << '\n';
        if (ok) ++passed;
        else { ++failed; std::cout << result.log << "\nCALLS:\n" << result.calls << '\n'; }
    };
    uint8_t raw[AVGL_HP_TL_PROP_ROW_BYTES] = {};
    avgl_host_trust_entry row = {};
    const int zero = avgl_host_trust_unpack(raw, sizeof(raw), &row, 1);
    check("pinned UQTL oracle accepts zero-family row", zero == 1 && row.flags == 0, {zero, "", ""});
    raw[20] = 4;
    const int reserved = avgl_host_trust_unpack(raw, sizeof(raw), &row, 1);
    check("pinned UQTL oracle refuses reserved flag", reserved == -1, {reserved, "", ""});

    const char* configured_bin = std::getenv("UNIQVGPU_BIN_DIR");
    const fs::path bin = fs::absolute(configured_bin ? configured_bin : "bin");
    const fs::path fixture = fs::absolute("tests/uniq-vgpu/create_gl_journal_fixture.py");
    char tmp[] = "/tmp/gl-trust-types-XXXXXX";
    if (!mkdtemp(tmp)) return 2;
    const fs::path base = tmp;
    std::vector<std::string> setup_cmd{"python3", fixture.string(), base.string(), "zero-row", "zero-only", "gen-max",
                                       "gen-over", "gen-zero", "gen-invalid", "gen-duplicate-bad",
                                       "gen-duplicate-valid", "reserved-flag"};
    const Result setup = run(setup_cmd, base / "setup.log", base / "no-calls",
                             {{"PYTHONDONTWRITEBYTECODE", "1"}, {"UNIQVGPU_BIN_DIR", bin.string()}});
    if (setup.rc != 0) { std::cerr << "fixture setup failed: " << setup.log; return 2; }
    std::ifstream metadata(base / "fixture.txt");
    std::string oldid, newid, trust;
    std::getline(metadata, oldid); std::getline(metadata, newid); std::getline(metadata, trust);
    if (oldid.size() != 16 || newid.size() != 16 || trust.size() != 96) return 2;
    const std::string oldcd = trust.substr(0, 40), newcd = trust.substr(48, 40);
    auto guest = [&](const std::string& tag, const std::string& rows, const std::string& generation) {
        const fs::path root = base / ("root-" + tag), calls = base / ("calls-" + std::to_string(++serial));
        const char* path = std::getenv("PATH");
        return run({"/bin/bash", (bin / "uniq-vgpu-guest-install").string(), (base / "package").string(),
                    "--gl-only", "--dry-run"}, base / ("guest-" + std::to_string(serial) + ".log"), calls,
                   {{"UNIQVGPU_GUEST_TEST_ROOT", root.string()}, {"FAKE_CALLS", calls.string()},
                    {"FAKE_IOREG_TRUST", rows}, {"FAKE_IOREG_TRUSTGEN", generation},
                    {"PATH", (root / "pathbin").string() + ":" + (path ? path : "/usr/bin:/bin")}});
    };
    auto test = [&](const std::string& tag, const std::string& rows, const std::string& generation,
                    bool expect_pass, const std::string& need = "") {
        const Result r = guest(tag, rows, generation);
        const fs::path root = base / ("root-" + tag);
        const bool ok = r.rc == (expect_pass ? 0 : 2) && r.calls.find("glinst ") == std::string::npos &&
                        !fs::exists(root / "var/db/uniqvgpu-kext-backups/gl-live") &&
                        (need.empty() || r.log.find(need) != std::string::npos);
        check(tag, ok, r);
    };
    test("zero-row", oldcd + "00000000" + newcd + "01000000", "2", true);
    test("zero-only", oldcd + "01000000" + newcd + "00000000", "2", false,
         "not in the guest's live GL trust");
    test("gen-max", trust, "4294967295", true);
    test("gen-over", trust, "4294967296", false);
    test("gen-zero", trust, "0", false);
    test("gen-invalid", trust, "invalid", false);
    test("gen-duplicate-bad", trust, "2\n  |     \"UniqVGPUTrustGeneration\" = invalid", false);
    test("gen-duplicate-valid", trust, "2\n  |     \"UniqVGPUTrustGeneration\" = 3", false);
    test("reserved-flag", oldcd + "04000000" + newcd + "01000000", "2", false);
    fs::remove_all(base);
    std::cout << "RESULT " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
