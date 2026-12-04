// SPDX-License-Identifier: GPL-2.0-or-later
// Production-wrapper CLI checks with deterministic fixture-root tool doubles.
// These checks model lock ownership; they are not macOS, GPU, or E2E evidence.
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <string>
#include <thread>
#include <vector>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif

namespace fs = std::filesystem;
using namespace std::chrono_literals;
namespace {
std::string read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}
void write_file(const fs::path& path, const std::string& value, mode_t mode = 0644) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << value;
    if (!out || chmod(path.c_str(), mode) != 0) std::abort();
}
bool wait_for(const std::function<bool()>& condition, int seconds = 10) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    do {
        if (condition()) return true;
        std::this_thread::sleep_for(20ms);
    } while (std::chrono::steady_clock::now() < deadline);
    return condition();
}
struct Child {
    pid_t pid = -1;
    int status = 0;
    bool reaped = false;
    bool done() {
        if (reaped) return true;
        int value = 0;
        const pid_t result = waitpid(pid, &value, WNOHANG);
        if (result == pid) { status = value; reaped = true; }
        return reaped;
    }
    int rc() const { return reaped && WIFEXITED(status) ? WEXITSTATUS(status) : -1; }
};
Child spawn(const std::vector<std::string>& command, const fs::path& log,
            const std::map<std::string, std::string>& env) {
    const pid_t pid = fork();
    if (pid < 0) std::abort();
    if (pid == 0) {
        const int fd = open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd < 0 || dup2(fd, STDOUT_FILENO) < 0 || dup2(fd, STDERR_FILENO) < 0) _exit(125);
        close(fd);
        for (const char* key : {"FAKE_GL_HOLD", "FAKE_GL_DIE_AFTER_FLIP", "FAKE_GL_FAIL",
                                "FAKE_GL_FAIL_AFTER_FLIP", "AUDIT_GL_ROLE", "AUDIT_DIE_AFTER_MKDIR",
                                "AUDIT_HOOK_LOCK"})
            unsetenv(key);
        for (const auto& pair : env) setenv(pair.first.c_str(), pair.second.c_str(), 1);
        std::vector<char*> args;
        for (const auto& arg : command) args.push_back(const_cast<char*>(arg.c_str()));
        args.push_back(nullptr);
        execvp(args[0], args.data());
        _exit(126);
    }
    return Child{pid, 0, false};
}
bool wait_child(Child& child, int seconds = 10) {
    return wait_for([&] { return child.done(); }, seconds);
}
void stop_child(Child& child) {
    if (!child.done()) { kill(child.pid, SIGKILL); wait_child(child, 3); }
}
}

int main() {
#ifdef __linux__
    // Reap the deliberately orphaned fixture installer instead of leaving it
    // to the host's init process. This affects the fixture only.
    if (prctl(PR_SET_CHILD_SUBREAPER, 1) != 0) return 2;
#endif
    const char* configured_bin = std::getenv("UNIQVGPU_BIN_DIR");
    const fs::path bin = fs::absolute(configured_bin ? configured_bin : "bin");
    const fs::path fixture = fs::absolute("tests/uniq-vgpu/create_gl_journal_fixture.py");
    char tmp[] = "/tmp/gl-lock-lifetime-XXXXXX";
    if (!mkdtemp(tmp)) return 2;
    const fs::path base = tmp;
    Child setup = spawn({"python3", fixture.string(), base.string(), "stale", "no-pid", "child",
                         "guard-link", "guard-directory", "missing-perl", "failed-perl",
                         "legacy-live", "legacy-unknown", "guard-interrupt"},
                        base / "setup.log", {{"PYTHONDONTWRITEBYTECODE", "1"},
                                             {"UNIQVGPU_BIN_DIR", bin.string()}});
    if (!wait_child(setup) || setup.rc() != 0) {
        std::cerr << "fixture setup failed: " << read_file(base / "setup.log");
        stop_child(setup); return 2;
    }
    std::ifstream metadata(base / "fixture.txt");
    std::string oldid, newid, trust;
    std::getline(metadata, oldid); std::getline(metadata, newid); std::getline(metadata, trust);
    if (oldid.size() != 16 || newid.size() != 16 || trust.size() != 96) return 2;
    const fs::path package = base / "package";
    const char* inherited_path = std::getenv("PATH");
    const std::string path = inherited_path ? inherited_path : "/usr/bin:/bin";
    auto root_for = [&](const std::string& name) { return base / ("root-" + name); };
    auto lock_for = [](const fs::path& root) { return root / "var/db/uniqvgpu-kext-backups/gl-live.lock"; };
    auto link_for = [](const fs::path& root) { return root / "Library/GPUBundles/UniqVGPUGL.bundle"; };
    auto pending_for = [](const fs::path& root) { return root / "var/db/uniqvgpu-kext-backups/gl-live/pending.sh"; };
    int serial = 0, passed = 0, failed = 0;
    auto start = [&](const fs::path& root, const std::string& role, const fs::path& hold,
                     std::map<std::string, std::string> extra = {}) {
        const fs::path calls = base / ("calls-" + std::to_string(++serial));
        extra["UNIQVGPU_GUEST_TEST_ROOT"] = root.string(); extra["FAKE_CALLS"] = calls.string();
        extra["FAKE_IOREG_TRUST"] = trust; extra["FAKE_IOREG_TRUSTGEN"] = "2";
        extra["PATH"] = (root / "pathbin").string() + ":" + path;
        extra["AUDIT_GL_ROLE"] = role; extra["FAKE_GL_HOLD"] = hold.string();
        return spawn({"/bin/bash", (bin / "uniq-vgpu-guest-install").string(), package.string(), "--gl-only"},
                     base / ("guest-" + std::to_string(serial) + ".log"), extra);
    };
    auto check = [&](const std::string& name, bool value) {
        std::cout << (value ? "PASS " : "FAIL ") << name << '\n';
        if (value) ++passed; else ++failed;
    };

    // Both contenders read the same stale owner. The rm double delays the
    // second removal until the first contender is inside its installer.
    {
        const fs::path root = root_for("stale"), lock = lock_for(root), gate = base / "stale-gate";
        fs::create_directories(lock); fs::create_directories(gate);
        const pid_t absent_pid = 2147483647;
        if (kill(absent_pid, 0) == 0 || errno != ESRCH) return 2;
        write_file(lock / "pid", std::to_string(absent_pid) + "\n");
        write_file(root / "pathbin/rm", R"SH(#!/bin/sh
if [ "${1:-}" = -rf ] && [ "${2:-}" = "$AUDIT_LOCK" ]; then
  : > "$AUDIT_GATE/$AUDIT_GL_ROLE.remove"
  if [ "$AUDIT_GL_ROLE" = a ]; then
    while [ ! -e "$AUDIT_GATE/b.remove" ] && [ ! -e "$AUDIT_GATE/b.refused" ] && [ ! -e "$AUDIT_GATE/stop" ]; do /bin/sleep 0.02; done
  else
    while [ ! -e "$AUDIT_GATE/a.entered" ] && [ ! -e "$AUDIT_GATE/stop" ]; do /bin/sleep 0.02; done
  fi
fi
exec /bin/rm "$@"
)SH", 0755);
        const std::map<std::string, std::string> env{{"AUDIT_LOCK", lock.string()}, {"AUDIT_GATE", gate.string()}};
        Child a = start(root, "a", gate / "a", env);
        const int a_log = serial;
        const bool reached_a = wait_for([&] { return fs::exists(gate / "a.remove") ||
                                                     fs::exists(gate / "a.entered") || a.done(); });
        Child b = start(root, "b", gate / "b", env);
        const int b_log = serial;
        // A correctly serialized contender can refuse without reaching rm.
        // Release the first rm double when that terminal is observed.
        const bool b_progress = wait_for([&] { return fs::exists(gate / "b.remove") || b.done(); });
        if (b.done()) write_file(gate / "b.refused", "");
        const bool settled = wait_for([&] { return fs::exists(gate / "a.entered") &&
                                                  (fs::exists(gate / "b.entered") || b.done()); });
        const bool ok = reached_a && b_progress && settled && fs::exists(gate / "a.entered") &&
                        !fs::exists(gate / "b.entered") && b.done() && b.rc() == 2;
        check("stale takeover retains exactly one active installer", ok);
        if (!ok) std::cout << "  reached=" << reached_a << " settled=" << settled
                          << " a.remove=" << fs::exists(gate / "a.remove")
                          << " b.remove=" << fs::exists(gate / "b.remove")
                          << " a.entered=" << fs::exists(gate / "a.entered")
                          << " b.entered=" << fs::exists(gate / "b.entered")
                          << " a.rc=" << a.rc() << " b.rc=" << b.rc() << '\n'
                          << read_file(base / ("guest-" + std::to_string(a_log) + ".log"))
                          << read_file(base / ("guest-" + std::to_string(b_log) + ".log"));
        write_file(gate / "stop", ""); write_file(gate / "a.release", ""); write_file(gate / "b.release", "");
        if (!wait_child(a)) stop_child(a);
        if (!wait_child(b)) stop_child(b);
    }

    // End the old implementation in the actual mkdir-to-PID window. A
    // replacement without that directory window takes the ordinary path.
    {
        const fs::path root = root_for("no-pid"), lock = lock_for(root), gate = base / "no-pid-gate";
        fs::create_directories(gate);
        write_file(root / "pathbin/mkdir", R"SH(#!/bin/sh
if [ "${AUDIT_DIE_AFTER_MKDIR:-0}" = 1 ] && [ "${1:-}" = "$AUDIT_LOCK" ]; then
  /bin/mkdir "$@" || exit $?
  : > "$AUDIT_GATE/hooked"
  kill -KILL "$PPID"
  exit 0
fi
exec /bin/mkdir "$@"
)SH", 0755);
        Child a = start(root, "a", gate / "a", {{"AUDIT_LOCK", lock.string()}, {"AUDIT_GATE", gate.string()},
                                                  {"AUDIT_DIE_AFTER_MKDIR", "1"}});
        const int a_log = serial;
        const bool reached = wait_for([&] { return fs::exists(gate / "hooked") ||
                                                   fs::exists(gate / "a.entered") || a.done(); });
        if (fs::exists(gate / "a.entered")) write_file(gate / "a.release", "");
        if (!wait_child(a)) stop_child(a);
        bool recovered = false;
        int b_log = 0;
        int b_rc = -1;
        if (fs::exists(gate / "hooked")) {
            Child b = start(root, "b", gate / "b");
            b_log = serial;
            const bool entered = wait_for([&] { return fs::exists(gate / "b.entered") || b.done(); });
            if (fs::exists(gate / "b.entered")) write_file(gate / "b.release", "");
            if (!wait_child(b)) stop_child(b);
            b_rc = b.rc();
            recovered = entered && b.rc() == 0;
        } else {
            recovered = a.rc() == 0 && !fs::exists(lock);
        }
        check("legacy directory creation window does not permanently block", reached && recovered);
        if (!(reached && recovered)) {
            std::cout << "  reached=" << reached << " hooked=" << fs::exists(gate / "hooked")
                      << " a.rc=" << a.rc() << " b.rc=" << b_rc << '\n'
                      << read_file(base / ("guest-" + std::to_string(a_log) + ".log"));
            if (b_log) std::cout << read_file(base / ("guest-" + std::to_string(b_log) + ".log"));
        }
    }

    // A wrapper is killed while its installer double is held before the
    // flip. A second wrapper must not start another installer until it ends.
    {
        const fs::path root = root_for("child"), gate = base / "child-gate";
        fs::create_directories(gate);
        const fs::path stub = root / "pathbin/gl-installer-double";
        std::string bytes = read_file(stub);
        const std::string needle = "if [ -n \"${FAKE_GL_HOLD:-}\" ]; then";
        const auto pos = bytes.find(needle);
        if (pos == std::string::npos) return 2;
        bytes.insert(pos + needle.size(), "\n        echo $$ > \"$FAKE_GL_HOLD.pid\"");
        write_file(stub, bytes, 0755);
        Child a = start(root, "a", gate / "a");
        const int a_log = serial;
        const bool entered = wait_for([&] { return fs::exists(gate / "a.entered") || a.done(); });
        const std::string original_pending = read_file(pending_for(root));
        const fs::path original_link = fs::read_symlink(link_for(root));
        pid_t installer_pid = -1;
        if (fs::exists(gate / "a.pid")) installer_pid = static_cast<pid_t>(std::stol(read_file(gate / "a.pid")));
        if (!a.done()) { kill(a.pid, SIGKILL); wait_child(a); }
        Child b = start(root, "b", gate / "b");
        const int b_log = serial;
        const bool settled = wait_for([&] { return fs::exists(gate / "b.entered") || b.done(); });
        const bool installer_alive = installer_pid > 1 && kill(installer_pid, 0) == 0;
        const bool ok = entered && settled && installer_alive && b.done() && b.rc() == 2 &&
                        !fs::exists(gate / "b.entered") && read_file(pending_for(root)) == original_pending &&
                        fs::read_symlink(link_for(root)) == original_link;
        check("surviving installer keeps exclusion after wrapper death", ok);
        if (!ok) std::cout << "  entered=" << entered << " settled=" << settled << " installer_alive="
                          << installer_alive << " installer_pid=" << installer_pid << " b.rc=" << b.rc()
                          << " b.entered=" << fs::exists(gate / "b.entered") << '\n'
                          << read_file(base / ("guest-" + std::to_string(a_log) + ".log"))
                          << read_file(base / ("guest-" + std::to_string(b_log) + ".log"));
        write_file(gate / "a.release", ""); write_file(gate / "b.release", "");
        if (!wait_child(b)) stop_child(b);
        bool installer_done = false;
        if (installer_pid > 1) {
            installer_done = wait_for([&] { int status = 0; const pid_t r = waitpid(installer_pid, &status, WNOHANG);
                return r == installer_pid || (r < 0 && errno == ECHILD && kill(installer_pid, 0) != 0); }, 10);
        }
        stop_child(a);
#ifdef __linux__
        // The command-substitution shell may outlive the installer briefly.
        // Wait for this fixture's adopted descendants rather than racing the
        // guard-release check against their final closes.
        const bool descendants_done = wait_for([&] {
            int status = 0;
            pid_t reaped = 0;
            do { reaped = waitpid(-1, &status, WNOHANG); } while (reaped > 0);
            return reaped < 0 && errno == ECHILD;
        }, 10);
#else
        const bool descendants_done = installer_done;
#endif
        Child c = start(root, "c", gate / "c");
        const int c_log = serial;
        const bool c_settled = wait_for([&] { return fs::exists(gate / "c.entered") || c.done(); });
        const bool c_entered = fs::exists(gate / "c.entered");
        if (c_entered) write_file(gate / "c.release", "");
        if (!wait_child(c)) stop_child(c);
        const fs::path state = pending_for(root).parent_path() / "state.sh";
        const bool recovered = installer_done && descendants_done && c_settled && !c_entered && c.rc() == 0 &&
            !fs::exists(pending_for(root)) && fs::read_symlink(link_for(root)).filename() == ("UniqVGPUGL-" + newid + ".bundle") &&
            read_file(state).find("GL_LIVE_ACTIVE=\"" + newid + "\"") != std::string::npos;
        check("guard releases and pending transition recovers after the surviving installer exits", recovered);
        if (!recovered) std::cout << "  installer_done=" << installer_done << " descendants_done=" << descendants_done
                                  << " entered=" << c_entered << " rc=" << c.rc() << '\n'
                                  << read_file(base / ("guest-" + std::to_string(c_log) + ".log"));
    }

    // The guard is a persistent lock identity, not a path to follow or an
    // optional check. These negatives use real wrapper processes and inspect
    // the link and journal; the root and platform tools remain doubles.
    auto reject_without_mutation = [&](const std::string& name, const std::string& tag,
                                       const std::function<bool()>& intact) {
        const fs::path root = root_for(tag), gate = base / (tag + "-gate"), hold = gate / "a";
        fs::create_directories(gate);
        const fs::path initial_link = fs::read_symlink(link_for(root));
        Child p = start(root, "a", hold);
        const int log = serial;
        const bool settled = wait_for([&] { return fs::exists(gate / "a.entered") || p.done(); });
        const bool ok = settled && p.done() && p.rc() == 2 && !fs::exists(gate / "a.entered") &&
                        !fs::exists(pending_for(root)) && fs::read_symlink(link_for(root)) == initial_link && intact();
        check(name, ok);
        if (!ok) std::cout << "  settled=" << settled << " entered=" << fs::exists(gate / "a.entered")
                           << " rc=" << p.rc() << '\n' << read_file(base / ("guest-" + std::to_string(log) + ".log"));
        write_file(gate / "a.release", "");
        if (!wait_child(p)) stop_child(p);
    };
    {
        const fs::path root = root_for("guard-link"), guard = lock_for(root).parent_path() / "gl-live.guard";
        const fs::path target = base / "guard-link-target";
        fs::create_directories(guard.parent_path());
        write_file(target, "guard sentinel\n");
        fs::create_symlink(target, guard);
        reject_without_mutation("symlinked lock guard is refused before mutation", "guard-link", [&] {
            return fs::is_symlink(guard) && read_file(target) == "guard sentinel\n";
        });
    }
    {
        const fs::path root = root_for("guard-directory"), guard = lock_for(root).parent_path() / "gl-live.guard";
        fs::create_directories(guard);
        reject_without_mutation("nonregular lock guard is refused before mutation", "guard-directory", [&] {
            return fs::is_directory(guard);
        });
    }
    {
        const fs::path root = root_for("missing-perl"), perl = root / "usr/bin/perl";
        if (!fs::remove(perl)) return 2;
        reject_without_mutation("unavailable lock tool is refused before mutation", "missing-perl", [&] {
            return !fs::exists(perl);
        });
    }
    {
        const fs::path root = root_for("failed-perl"), perl = root / "usr/bin/perl";
        if (!fs::remove(perl)) return 2;
        write_file(perl, "#!/bin/sh\nexit 74\n", 0755);
        reject_without_mutation("lock-tool failure is refused before mutation", "failed-perl", [&] {
            return read_file(perl) == "#!/bin/sh\nexit 74\n";
        });
    }
    {
        const fs::path root = root_for("legacy-live"), lock = lock_for(root);
        fs::create_directories(lock);
        write_file(lock / "pid", std::to_string(getpid()) + "\n");
        reject_without_mutation("a live legacy owner remains a refusal", "legacy-live", [&] {
            return read_file(lock / "pid") == std::to_string(getpid()) + "\n";
        });
    }
    {
        const fs::path root = root_for("legacy-unknown"), lock = lock_for(root);
        fs::create_directories(lock);
        reject_without_mutation("an unidentifiable legacy owner remains a refusal", "legacy-unknown", [&] {
            return fs::is_directory(lock) && !fs::exists(lock / "pid");
        });
    }
    {
        // Stop the wrapper after it opens its guard but before its lock helper
        // enters flock. This hook exists only in the fixture-root Perl double.
        const fs::path root = root_for("guard-interrupt"), gate = base / "guard-interrupt-gate";
        const fs::path perl = root / "usr/bin/perl";
        fs::create_directories(gate);
        if (!fs::remove(perl)) return 2;
        write_file(perl, R"SH(#!/bin/sh
if [ "${AUDIT_HOOK_LOCK:-0}" = 1 ]; then
  : > "$AUDIT_GATE/helper-ready"
  while [ ! -e "$AUDIT_GATE/helper-release" ]; do /bin/sleep 0.02; done
fi
exec /usr/bin/perl "$@"
)SH", 0755);
        Child a = start(root, "a", gate / "a", {{"AUDIT_HOOK_LOCK", "1"}, {"AUDIT_GATE", gate.string()}});
        const int a_log = serial;
        const bool reached = wait_for([&] { return fs::exists(gate / "helper-ready") ||
                                                   fs::exists(gate / "a.entered") || a.done(); });
        const bool hooked = fs::exists(gate / "helper-ready") && !a.done();
        if (!a.done()) { kill(a.pid, SIGKILL); wait_child(a); }
        Child b = start(root, "b", gate / "b");
        const int b_log = serial;
        const bool b_settled = wait_for([&] { return fs::exists(gate / "b.entered") || b.done(); });
        const bool b_entered = fs::exists(gate / "b.entered");
        write_file(gate / "helper-release", ""); write_file(gate / "a.release", "");
        write_file(gate / "b.release", "");
        if (!wait_child(b)) stop_child(b);
        const bool ok = reached && hooked && b_settled && b_entered && b.rc() == 0;
        check("interruption before guard acquisition leaves no permanent lock", ok);
        if (!ok) std::cout << "  reached=" << reached << " hooked=" << hooked << " entered=" << b_entered
                           << " b.rc=" << b.rc() << '\n'
                           << read_file(base / ("guest-" + std::to_string(a_log) + ".log"))
                           << read_file(base / ("guest-" + std::to_string(b_log) + ".log"));
    }
    // Reap any now-finished descendants of the killed wrapper.
    wait_for([&] {
        int status = 0;
        pid_t reaped = 0;
        do { reaped = waitpid(-1, &status, WNOHANG); } while (reaped > 0);
        return reaped < 0 && errno == ECHILD;
    }, 5);
    fs::remove_all(base);
    std::cout << "RESULT " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
