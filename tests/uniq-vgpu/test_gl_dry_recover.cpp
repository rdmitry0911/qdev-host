// SPDX-License-Identifier: GPL-2.0-or-later
// Native CLI checks for read-only projection of an interrupted GL transition.
// The rooted installer, codesign and ioreg boundaries are doubles, not guest evidence.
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
std::map<std::string, std::string> snapshot(const fs::path& root) {
    std::map<std::string, std::string> result;
    const fs::path parent = root / "var/db/uniqvgpu-kext-backups";
    if (fs::exists(parent)) for (const auto& entry : fs::recursive_directory_iterator(parent)) {
        const std::string relative = fs::relative(entry.path(), parent).string();
        if (entry.is_symlink()) result[relative] = "link:" + fs::read_symlink(entry.path()).string();
        else if (entry.is_directory()) result[relative] = "dir";
        else if (entry.is_regular_file()) result[relative] = "file:" + read_file(entry.path());
        else result[relative] = "other";
    }
    const fs::path link = root / "Library/GPUBundles/UniqVGPUGL.bundle";
    if (fs::is_symlink(link)) result["GL-link"] = fs::read_symlink(link).string();
    else result["GL-link"] = present(link) ? "not-a-link" : "absent";
    return result;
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
bool remove_line(std::string& text, const std::string& key) {
    const std::string prefix = key + "=\"";
    const auto start = text.find(prefix);
    if (start == std::string::npos) return false;
    const auto end = text.find('\n', start);
    if (end == std::string::npos) return false;
    text.erase(start, end - start + 1);
    return true;
}
}

int main() {
    const char* configured_bin = std::getenv("UNIQVGPU_BIN_DIR");
    const fs::path bin = fs::absolute(configured_bin ? configured_bin : "bin");
    const fs::path fixture = fs::absolute("tests/uniq-vgpu/create_gl_journal_fixture.py");
    char tmp[] = "/tmp/gl-dry-recover-XXXXXX";
    if (!mkdtemp(tmp)) return 2;
    const fs::path base = tmp;
    const Result setup = run({"python3", fixture.string(), base.string(), "afterflip", "unflipped", "unresolved",
                              "pending-dir", "state-dir", "missing-from-sha", "bad-from-sha", "missing-installer",
                              "bad-installer", "missing-installer-sha", "bad-installer-sha", "from-none",
                              "bad-none-sha", "bad-existing-state"},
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
    auto guest = [&](const fs::path& root, const std::vector<std::string>& args,
                     std::map<std::string, std::string> extra = {}) {
        const std::string n = std::to_string(++serial);
        const fs::path calls = base / ("calls-" + n);
        const char* path = std::getenv("PATH");
        extra["UNIQVGPU_GUEST_TEST_ROOT"] = root.string(); extra["FAKE_CALLS"] = calls.string();
        extra["FAKE_IOREG_TRUST"] = trust; extra["FAKE_IOREG_TRUSTGEN"] = "2";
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
    auto dry_install = install; dry_install.push_back("--dry-run");
    auto interrupt_after_flip = [&](const fs::path& root) {
        const Result r = guest(root, install, {{"FAKE_GL_DIE_AFTER_FLIP", "1"}});
        return std::make_pair(r, on_link(root, newid) && fs::is_regular_file(live(root) / "pending.sh") &&
                                  !present(live(root) / "state.sh"));
    };
    auto leave_unflipped = [&](const fs::path& root) {
        const fs::path shim = root / "pathbin/rm";
        write_file(shim, "#!/bin/sh\ncase \"$*\" in *gl-live/pending.sh*) exit 1;; esac\nexec /bin/rm \"$@\"\n", 0755);
        const Result r = guest(root, install, {{"FAKE_GL_FAIL", "1"}});
        fs::remove(shim);
        return std::make_pair(r, on_link(root, oldid) && fs::is_regular_file(live(root) / "pending.sh"));
    };
    {
        const fs::path root = root_for("afterflip");
        const auto initial = interrupt_after_flip(root);
        if (!initial.second) check("interrupted flip fixture", false, initial.first);
        else {
            const auto before = snapshot(root);
            const Result dry = guest(root, {"--gl-rollback", "--dry-run"});
            check("dry rollback projects interrupted flip without writes", dry.rc == 0 && snapshot(root) == before &&
                  dry.calls.find("glinst ") == std::string::npos, dry);
            const Result actual = guest(root, {"--gl-rollback"});
            check("live rollback resolves same interrupted flip", actual.rc == 0 && on_link(root, oldid) &&
                  !present(live(root) / "pending.sh"), actual);
        }
    }
    {
        const fs::path root = root_for("unflipped");
        const auto initial = leave_unflipped(root);
        if (!initial.second) check("unflipped pending fixture", false, initial.first);
        else {
            const auto before = snapshot(root);
            const Result dry = guest(root, dry_install);
            check("dry install projects unflipped pending without writes", dry.rc == 0 && snapshot(root) == before &&
                  dry.calls.find("glinst ") == std::string::npos, dry);
            const Result actual = guest(root, install);
            check("live install resolves same unflipped pending", actual.rc == 0 && on_link(root, newid) &&
                  !present(live(root) / "pending.sh"), actual);
        }
    }
    {
        const fs::path root = root_for("unresolved");
        const auto initial = leave_unflipped(root);
        if (!initial.second) check("unresolved pending fixture", false, initial.first);
        else {
            const fs::path pending = live(root) / "pending.sh";
            std::string bytes = read_file(pending);
            if (!replace_line(bytes, "GL_PEND_FROM", "deadbeefdeadbeef")) return 2;
            write_file(pending, bytes);
            const auto before = snapshot(root);
            const Result dry = guest(root, dry_install);
            check("dry install refuses unresolved pending without writes", dry.rc == 2 && snapshot(root) == before &&
                  dry.calls.find("glinst ") == std::string::npos, dry);
        }
    }
    {
        const fs::path root = root_for("pending-dir");
        fs::create_directories(live(root) / "pending.sh");
        const auto before = snapshot(root);
        const Result dry = guest(root, dry_install);
        check("dry install refuses nonregular pending without writes", dry.rc == 2 && snapshot(root) == before &&
              dry.calls.find("glinst ") == std::string::npos, dry);
    }
    {
        const fs::path root = root_for("state-dir");
        const auto initial = interrupt_after_flip(root);
        if (!initial.second) check("occupied state fixture", false, initial.first);
        else {
            fs::create_directory(live(root) / "state.sh");
            const auto before = snapshot(root);
            const Result dry = guest(root, {"--gl-rollback", "--dry-run"});
            check("dry rollback refuses nonregular state destination without writes", dry.rc == 2 &&
                  snapshot(root) == before && dry.calls.find("glinst ") == std::string::npos, dry);
        }
    }
    // A surviving record has to carry every identity needed to publish a
    // usable state. Start with a real interrupted fixture, then independently
    // remove or damage one field; keep the observed target and record intact.
    struct BadRecord { const char* tag; const char* key; const char* value; bool remove; };
    const BadRecord bad_records[] = {
        {"missing-from-sha", "GL_PEND_FROM_SHA", "", true},
        {"bad-from-sha", "GL_PEND_FROM_SHA", "not-a-sha", false},
        {"missing-installer", "GL_PEND_INSTALLER", "", true},
        {"bad-installer", "GL_PEND_INSTALLER", "wrong-name.sh", false},
        {"missing-installer-sha", "GL_PEND_INSTALLER_SHA", "", true},
        {"bad-installer-sha", "GL_PEND_INSTALLER_SHA", "not-a-sha", false},
    };
    for (const auto& bad : bad_records) {
        const fs::path root = root_for(bad.tag), pending = live(root) / "pending.sh", state = live(root) / "state.sh";
        const auto initial = interrupt_after_flip(root);
        if (!initial.second) { check(std::string(bad.tag) + " fixture", false, initial.first); continue; }
        std::string bytes = read_file(pending);
        if (!(bad.remove ? remove_line(bytes, bad.key) : replace_line(bytes, bad.key, bad.value))) return 2;
        write_file(pending, bytes);
        const auto before = snapshot(root);
        const Result dry = guest(root, {"--gl-rollback", "--dry-run"});
        check(std::string(bad.tag) + " dry refuses incomplete record", dry.rc == 2 && snapshot(root) == before &&
              dry.log.find("pending transition unresolved") != std::string::npos &&
              dry.calls.find("glinst ") == std::string::npos, dry);
        const Result actual = guest(root, {"--gl-rollback"});
        check(std::string(bad.tag) + " recovery retains record", actual.rc == 2 && on_link(root, newid) &&
              fs::is_regular_file(pending) && read_file(pending) == bytes && !present(state) &&
              actual.calls.find("glinst ") == std::string::npos, actual);
    }
    {
        const fs::path root = root_for("from-none"), pending = live(root) / "pending.sh", state = live(root) / "state.sh";
        if (!fs::remove(link(root))) return 2;
        const auto initial = interrupt_after_flip(root);
        if (!initial.second) check("none predecessor fixture", false, initial.first);
        else {
            const std::string bytes = read_file(pending);
            const auto before = snapshot(root);
            const Result dry = guest(root, {"--gl-rollback", "--dry-run"});
            check("none predecessor dry keeps valid dash sentinel", dry.rc == 2 && snapshot(root) == before &&
                  bytes.find("GL_PEND_FROM=\"none\"") != std::string::npos &&
                  bytes.find("GL_PEND_FROM_SHA=\"-\"") != std::string::npos &&
                  dry.log.find("no previous GL version") != std::string::npos, dry);
            const Result actual = guest(root, install);
            check("none predecessor recovery commits valid dash sentinel", actual.rc == 0 && on_link(root, newid) &&
                  !present(pending) && read_file(state).find("GL_LIVE_PREVIOUS=\"none\"") != std::string::npos &&
                  read_file(state).find("GL_LIVE_PREVIOUS_SHA=\"-\"") != std::string::npos &&
                  actual.calls.find("glinst ") == std::string::npos, actual);
        }
    }
    {
        const fs::path root = root_for("bad-none-sha"), pending = live(root) / "pending.sh", state = live(root) / "state.sh";
        if (!fs::remove(link(root))) return 2;
        const auto initial = interrupt_after_flip(root);
        if (!initial.second) check("bad none predecessor fixture", false, initial.first);
        else {
            std::string bytes = read_file(pending);
            if (!replace_line(bytes, "GL_PEND_FROM_SHA", std::string(64, 'a'))) return 2;
            write_file(pending, bytes);
            const auto before = snapshot(root);
            const Result dry = guest(root, dry_install);
            check("none predecessor rejects a non-dash SHA in dry mode", dry.rc == 2 && snapshot(root) == before &&
                  dry.log.find("pending transition unresolved") != std::string::npos, dry);
            const Result actual = guest(root, install);
            check("none predecessor retains a non-dash record", actual.rc == 2 && on_link(root, newid) &&
                  fs::is_regular_file(pending) && read_file(pending) == bytes && !present(state) &&
                  actual.calls.find("glinst ") == std::string::npos, actual);
        }
    }
    {
        const fs::path root = root_for("bad-existing-state"), pending = live(root) / "pending.sh", state = live(root) / "state.sh";
        const Result first = guest(root, install);
        const std::string old_state = read_file(state);
        const Result interrupted = guest(root, {"--gl-rollback"}, {{"FAKE_GL_DIE_AFTER_FLIP", "1"}});
        if (first.rc != 0 || old_state.empty() || !on_link(root, oldid) || !fs::is_regular_file(pending))
            check("existing state interrupted fixture", false, interrupted);
        else {
            std::string bytes = read_file(pending);
            if (!remove_line(bytes, "GL_PEND_INSTALLER")) return 2;
            write_file(pending, bytes);
            const Result actual = guest(root, install);
            check("incomplete pending preserves an existing state", actual.rc == 2 && on_link(root, oldid) &&
                  fs::is_regular_file(pending) && read_file(pending) == bytes && read_file(state) == old_state &&
                  actual.calls.find("glinst ") == std::string::npos, actual);
        }
    }
    fs::remove_all(base);
    std::cout << "RESULT " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
