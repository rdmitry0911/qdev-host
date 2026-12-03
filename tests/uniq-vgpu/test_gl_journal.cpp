// SPDX-License-Identifier: GPL-2.0-or-later
// Native black-box checks of the real guest wrapper using its existing rooted
// installer, codesign and ioreg doubles. These are not real guest/GPU evidence.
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
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;
namespace {
std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}
void write_file(const fs::path& p, const std::string& value, mode_t mode = 0644) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << value;
    if (!out || chmod(p.c_str(), mode) != 0) std::abort();
}
bool present(const fs::path& p) {
    std::error_code ec;
    return fs::exists(fs::symlink_status(p, ec));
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
        unsetenv("FAKE_GL_FAIL");
        unsetenv("FAKE_GL_FAIL_AFTER_FLIP");
        unsetenv("FAKE_GL_DIE_AFTER_FLIP");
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
    const char* configured_bin = std::getenv("UNIQVGPU_BIN_DIR");
    const fs::path bin = fs::absolute(configured_bin ? configured_bin : "bin");
    const fs::path fixture = fs::absolute("tests/uniq-vgpu/create_gl_journal_fixture.py");
    char tmp[] = "/tmp/gl-journal-XXXXXX";
    if (!mkdtemp(tmp)) return 2;
    const fs::path base = tmp;
    const Result setup = run({"python3", fixture.string(), base.string()}, base / "setup.log", base / "no-calls",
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
    auto guest = [&](const fs::path& root, const std::vector<std::string>& args,
                     std::map<std::string, std::string> extra = {}) {
        const std::string n = std::to_string(++serial);
        const fs::path calls = base / ("calls-" + n);
        const char* path = std::getenv("PATH");
        extra["UNIQVGPU_GUEST_TEST_ROOT"] = root.string();
        extra["FAKE_CALLS"] = calls.string();
        extra["FAKE_IOREG_TRUST"] = trust;
        extra["FAKE_IOREG_TRUSTGEN"] = "2";
        extra["PATH"] = (root / "pathbin").string() + ":" + (path ? path : "/usr/bin:/bin");
        std::vector<std::string> command{"/bin/bash", (bin / "uniq-vgpu-guest-install").string()};
        command.insert(command.end(), args.begin(), args.end());
        return run(command, base / ("guest-" + n + ".log"), calls, extra);
    };
    auto check = [&](const std::string& name, bool ok, const Result& result) {
        std::cout << (ok ? "PASS " : "FAIL ") << name << " rc=" << result.rc << '\n';
        if (ok) ++passed;
        else { ++failed; std::cout << result.log << "\nCALLS:\n" << result.calls << '\n'; }
    };
    const std::vector<std::string> install{(base / "package").string(), "--gl-only"};
    for (const std::string kind : {"pending-dir", "pending-symlink"}) {
        const fs::path root = root_for(kind), dir = live(root), pending = dir / "pending.sh";
        fs::create_directories(dir);
        if (kind == "pending-dir") fs::create_directory(pending);
        else fs::create_symlink(base / "unavailable-pending", pending);
        const Result r = guest(root, install);
        const bool untouched = kind == "pending-dir" ? fs::is_directory(pending) && fs::is_empty(pending)
                                                       : fs::is_symlink(pending);
        check(kind + " refuses before installer", r.rc == 2 && on_link(root, oldid) && untouched &&
              r.calls.find("glinst ") == std::string::npos, r);
    }
    for (const std::string kind : {"state-dir", "state-symlink"}) {
        const fs::path root = root_for(kind), dir = live(root), state = dir / "state.sh", pending = dir / "pending.sh";
        fs::create_directories(dir);
        const fs::path elsewhere = base / (kind + "-target");
        if (kind == "state-dir") fs::create_directory(state);
        else { fs::create_directory(elsewhere); fs::create_symlink(elsewhere, state); }
        const Result r = guest(root, install);
        const bool untouched = kind == "state-dir" ? fs::is_directory(state) && fs::is_empty(state)
                                                    : fs::is_symlink(state) && fs::is_empty(elsewhere);
        check(kind + " retains pending after flip", r.rc == 2 && on_link(root, newid) && untouched &&
              fs::is_regular_file(pending) && read_file(pending).find("GL_PEND_TO=\"" + newid + "\"") != std::string::npos, r);
    }
    const std::string rm_double =
        "#!/bin/sh\ncase \"$*\" in *gl-live/pending.sh*) printf 'entered\\n' > \"$FAULT_MARKER\"; "
        "[ \"$REMOVE_MODE\" = noop ] && exit 0; [ \"$REMOVE_MODE\" = gone ] && /bin/rm \"$@\"; "
        "exit 1 ;; esac\nexec /bin/rm \"$@\"\n";
    for (const std::string mode : {"fail", "noop", "gone"}) {
        for (const std::string side : {"from", "to"}) {
            const std::string kind = "remove-" + mode + "-" + side;
            const fs::path root = root_for(kind), pending = live(root) / "pending.sh", state = live(root) / "state.sh";
            const fs::path shim = root / "pathbin/rm", marker = root / "rm-entered";
            write_file(shim, rm_double, 0755);
            std::map<std::string, std::string> env{{"FAULT_MARKER", marker.string()}, {"REMOVE_MODE", mode}};
            if (side == "from") env["FAKE_GL_FAIL"] = "1";
            const Result r = guest(root, install, env);
            const bool after_flip = side == "to";
            const std::string state_bytes = read_file(state);
            const bool record_ok = mode == "gone" ? !present(pending) && r.log.find("is absent") != std::string::npos
                                                  : fs::is_regular_file(pending) &&
                                                    read_file(pending).find("GL_PEND_FROM=\"" + oldid + "\"") != std::string::npos &&
                                                    r.log.find("is kept") != std::string::npos;
            check(kind + " remains unresolved", r.rc == 2 && read_file(marker) == "entered\n" &&
                  on_link(root, after_flip ? newid : oldid) &&
                  record_ok && r.log.find("pending record") != std::string::npos &&
                  (!after_flip || (state_bytes.find("GL_LIVE_ACTIVE=\"" + newid + "\"") != std::string::npos &&
                                   state_bytes.find("GL_LIVE_PREVIOUS=\"" + oldid + "\"") != std::string::npos)), r);
            fs::remove(shim);
            if (mode == "gone") continue;
            const Result retry = guest(root, after_flip ? std::vector<std::string>{"--gl-rollback"} : install);
            check(kind + " later recovery", retry.rc == 0 && !present(pending) &&
                  on_link(root, after_flip ? oldid : newid) && fs::is_regular_file(state), retry);
        }
    }
    fs::remove_all(base);
    std::cout << "RESULT " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
