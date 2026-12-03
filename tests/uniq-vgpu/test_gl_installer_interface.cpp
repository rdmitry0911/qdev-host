// SPDX-License-Identifier: GPL-2.0-or-later
// Runs the actual old and B2 installers through the production wrapper. A
// bubblewrap root confines the old script's absolute /Library paths. macOS
// tools are scoped doubles: this is not guest/GPU or B2-correctness evidence.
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
const std::string old_sha = "c8ad7141f95353922eb610f91785525e86e2f67634bb64ba731d2ea4e9604a58";
const std::string b2_sha = "90b8164f08c371d046c035c17d60a99e97038c33413086bd8d4e4215b51c81fb";
std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}
void write_file(const fs::path& p, const std::string& value) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << value;
    if (!out) std::abort();
}
struct Result { int rc; std::string log; std::string calls; };
Result run(const std::vector<std::string>& command, const fs::path& log, const fs::path& calls,
           const std::map<std::string, std::string>& env = {}) {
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
bool replace_line(std::string& text, const std::string& key, const std::string& value) {
    const std::string prefix = key + "=\"";
    const auto start = text.find(prefix);
    if (start == std::string::npos) return false;
    const auto end = text.find('\n', start);
    if (end == std::string::npos) return false;
    text.replace(start, end - start, prefix + value + "\"");
    return true;
}
}

int main(int argc, char** argv) {
    if (argc != 3) { std::cerr << "usage: test_gl_installer_interface OLD_SCRIPT B2_SCRIPT\n"; return 2; }
    const fs::path old = fs::absolute(argv[1]), b2 = fs::absolute(argv[2]);
    const char* configured_bin = std::getenv("UNIQVGPU_BIN_DIR");
    const fs::path bin = fs::absolute(configured_bin ? configured_bin : "bin");
    const fs::path fixture = fs::absolute("tests/uniq-vgpu/create_gl_installer_fixture.py");
    char tmp[] = "/tmp/gl-installer-interface-XXXXXX";
    if (!mkdtemp(tmp)) return 2;
    const fs::path base = tmp;
    const Result oh = run({"sha256sum", old.string()}, base / "old-hash", base / "no-calls");
    const Result bh = run({"sha256sum", b2.string()}, base / "b2-hash", base / "no-calls");
    if (oh.rc != 0 || oh.log.substr(0, 64) != old_sha || bh.rc != 0 || bh.log.substr(0, 64) != b2_sha) {
        std::cerr << "exact old/B2 artifact SHA-256 mismatch\n"; return 2;
    }
    const Result setup = run({"python3", fixture.string(), base.string(), old.string(), b2.string()},
                             base / "setup.log", base / "no-calls",
                             {{"PYTHONDONTWRITEBYTECODE", "1"}, {"UNIQVGPU_BIN_DIR", bin.string()}});
    if (setup.rc != 0) { std::cerr << "fixture setup failed: " << setup.log; return 2; }
    std::ifstream metadata(base / "fixture.txt");
    std::string oldid, newid, trust;
    std::getline(metadata, oldid); std::getline(metadata, newid); std::getline(metadata, trust);
    if (oldid.size() != 16 || newid.size() != 16 || trust.size() != 96) return 2;
    int passed = 0, failed = 0, serial = 0;
    auto root_for = [&](const std::string& tag) { return base / ("root-" + tag); };
    auto live = [](const fs::path& root) { return root / "var/db/uniqvgpu-kext-backups/gl-live"; };
    auto link = [](const fs::path& root) { return root / "Library/GPUBundles/UniqVGPUGL.bundle"; };
    auto target = [](const fs::path& root, const std::string& id) {
        return root / "Library/Apple/System/Library/PrivateFrameworks" / ("UniqVGPUGL-" + id + ".bundle");
    };
    auto on_link = [&](const fs::path& root, const std::string& id) {
        std::error_code ec;
        return fs::read_symlink(link(root), ec) == target(root, id) && !ec;
    };
    auto guest = [&](const fs::path& root, const std::vector<std::string>& args) {
        const std::string n = std::to_string(++serial);
        const fs::path calls = base / ("calls-" + n);
        const std::string path = (root / "pathbin").string() + ":/usr/bin:/bin";
        std::vector<std::string> command{"bwrap", "--tmpfs", "/", "--ro-bind", "/usr", "/usr",
            "--symlink", "usr/bin", "/bin", "--symlink", "usr/lib", "/lib", "--symlink", "usr/lib64", "/lib64",
            "--ro-bind", "/etc", "/etc", "--ro-bind", "/srv", "/srv", "--dir", "/tmp", "--bind",
            base.string(), base.string(), "--dir", "/Library", "--bind", (root / "Library").string(), "/Library",
            "--dir", "/var", "--dir", "/var/db", "--bind", (root / "var/db").string(), "/var/db",
            "--dev", "/dev", "--proc", "/proc", "--unshare-user", "--uid", "0", "--gid", "0",
            "/bin/bash", (bin / "uniq-vgpu-guest-install").string()};
        command.insert(command.end(), args.begin(), args.end());
        return run(command, base / ("guest-" + n + ".log"), calls,
                   {{"UNIQVGPU_GUEST_TEST_ROOT", root.string()}, {"FAKE_CALLS", calls.string()},
                    {"FAKE_IOREG_TRUST", trust}, {"FAKE_IOREG_TRUSTGEN", "2"}, {"PATH", path}});
    };
    auto check = [&](const std::string& name, bool ok, const Result& result) {
        std::cout << (ok ? "PASS " : "FAIL ") << name << " rc=" << result.rc << '\n';
        if (ok) ++passed;
        else { ++failed; std::cout << result.log << "\nCALLS:\n" << result.calls << '\n'; }
    };
    for (const std::string tag : {"old", "old-dry"}) {
        const fs::path root = root_for(tag);
        std::vector<std::string> args{(base / "package-old").string(), "--gl-only"};
        if (tag == "old-dry") args.push_back("--dry-run");
        const Result r = guest(root, args);
        check(tag + " refuses before old installer", r.rc == 2 && on_link(root, oldid) &&
              r.calls.find("child-bash ") == std::string::npos && r.calls.find("ditto ") == std::string::npos &&
              !fs::exists(live(root) / "pending.sh"), r);
    }
    {
        const fs::path root = root_for("paired");
        const Result r = guest(root, {(base / "package-paired").string(), "--gl-only"});
        check("paired B2 installs through wrapper", r.rc == 0 && on_link(root, newid) &&
              r.calls.find("child-bash ") != std::string::npos && fs::is_regular_file(live(root) / "state.sh"), r);
        const Result back = guest(root, {"--gl-rollback"});
        check("paired B2 rollback through wrapper", back.rc == 0 && on_link(root, oldid) &&
              back.calls.find("child-bash ") != std::string::npos, back);
    }
    for (const std::string tag : {"rollback", "rollback-dry"}) {
        const fs::path root = root_for(tag), state = live(root) / "state.sh";
        const Result init = guest(root, {(base / "package-paired").string(), "--gl-only"});
        if (init.rc != 0 || !on_link(root, newid)) { check(tag + " fixture setup", false, init); continue; }
        const fs::path replacement = live(root) / ("install-gpu-bundle." + old_sha + ".sh");
        fs::copy_file(old, replacement);
        std::string bytes = read_file(state);
        if (!replace_line(bytes, "GL_LIVE_INSTALLER", replacement.filename()) ||
            !replace_line(bytes, "GL_LIVE_INSTALLER_SHA", old_sha)) return 2;
        write_file(state, bytes);
        std::vector<std::string> args{"--gl-rollback"};
        if (tag == "rollback-dry") args.push_back("--dry-run");
        const Result r = guest(root, args);
        check(tag + " refuses old saved installer", r.rc == 2 && on_link(root, newid) &&
              r.calls.find("child-bash ") == std::string::npos && read_file(state) == bytes &&
              !fs::exists(live(root) / "pending.sh"), r);
    }
    fs::remove_all(base);
    std::cout << "RESULT " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
