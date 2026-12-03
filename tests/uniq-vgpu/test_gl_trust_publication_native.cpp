// SPDX-License-Identifier: GPL-2.0-or-later
// Native CLI publication checks. The shim only controls fsync and scheduling;
// actual file descriptors, flock, path resolution and renames are exercised.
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
std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}
void write_file(const fs::path& p, const std::string& value) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << value;
    if (!out) std::abort();
}
struct Child { pid_t pid; fs::path log; };
struct Result { int rc; std::string log; };
Child start(const std::vector<std::string>& command, const fs::path& log, const std::string& shim,
            const std::map<std::string, std::string>& env = {}) {
    const pid_t pid = fork();
    if (pid == 0) {
        const int fd = open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd < 0 || dup2(fd, STDOUT_FILENO) < 0 || dup2(fd, STDERR_FILENO) < 0) _exit(125);
        close(fd);
        for (const char* name : {"UD1_RENAME_WAIT", "UD1_RENAME_RELEASE", "UD1_LOCK_STARTED", "UD1_LOCK_ACQUIRED",
                                 "UD1_FAIL_DIRSYNC", "UD1_FAIL_FILESYNC", "UD1_FSYNC_MARKER"}) unsetenv(name);
        setenv("PYTHONDONTWRITEBYTECODE", "1", 1); setenv("LD_PRELOAD", shim.c_str(), 1);
        for (const auto& pair : env) setenv(pair.first.c_str(), pair.second.c_str(), 1);
        std::vector<char*> args;
        for (const auto& arg : command) args.push_back(const_cast<char*>(arg.c_str()));
        args.push_back(nullptr);
        execvp(args[0], args.data());
        _exit(126);
    }
    return {pid, log};
}
Result finish(const Child& child) {
    if (child.pid < 0) return {-1, "fork failed"};
    int status = 0;
    while (waitpid(child.pid, &status, 0) < 0) if (errno != EINTR) return {-1, "waitpid failed"};
    return {WIFEXITED(status) ? WEXITSTATUS(status) : -1, read_file(child.log)};
}
bool wait_for(const fs::path& p, int milliseconds) {
    for (int i = 0; i < milliseconds; ++i) {
        if (fs::exists(p)) return true;
        usleep(1000);
    }
    return fs::exists(p);
}
std::string read_fd(int fd) {
    char buffer[512];
    const ssize_t n = read(fd, buffer, sizeof(buffer));
    return n >= 0 ? std::string(buffer, static_cast<size_t>(n)) : std::string();
}
}

int main(int argc, char** argv) {
    if (argc != 2) { std::cerr << "usage: test_gl_trust_publication_native FAULT_SHIM\n"; return 2; }
    const std::string shim = fs::absolute(argv[1]);
    const char* configured_bin = std::getenv("UNIQVGPU_BIN_DIR");
    const fs::path tool = fs::absolute(configured_bin ? configured_bin : "bin") / "uniq-vgpu-gl-trust";
    char tmp[] = "/tmp/gl-trust-publication-XXXXXX";
    if (!mkdtemp(tmp)) return 2;
    const fs::path base = tmp;
    const std::string old = std::string(40, '1') + " gl\n", firstrow = std::string(40, 'a') + " gl\n",
                      secondrow = std::string(40, 'b') + " gl\n";
    int passed = 0, failed = 0;
    auto check = [&](const std::string& name, bool ok, const Result& result) {
        std::cout << (ok ? "PASS " : "FAIL ") << name << " rc=" << result.rc << '\n';
        if (ok) ++passed;
        else { ++failed; std::cout << result.log << '\n'; }
    };
    {
        const fs::path out = base / "dirsync.txt", keep = base / "keep.txt", marker = base / "dirsync-marker";
        write_file(out, old); write_file(keep, firstrow);
        const int held = open(out.c_str(), O_RDONLY);
        if (held < 0) return 2;
        const Child child = start({"python3", tool.string(), out.string(), "--keep", keep.string()}, base / "dirsync.log", shim,
                                  {{"UD1_FAIL_DIRSYNC", "1"}, {"UD1_FSYNC_MARKER", marker.string()}});
        const Result r = finish(child);
        const std::string held_bytes = read_fd(held); close(held);
        check("directory sync uncertainty reports published successor", r.rc == 2 && fs::exists(marker) &&
              held_bytes == old && read_file(out).find(firstrow) != std::string::npos &&
              r.log.find("published") != std::string::npos && r.log.find("durability") != std::string::npos, r);
    }
    {
        const fs::path out = base / "filesync.txt", keep = base / "keep-file.txt", marker = base / "filesync-marker";
        write_file(out, old); write_file(keep, firstrow);
        const Result r = finish(start({"python3", tool.string(), out.string(), "--keep", keep.string()},
                                      base / "filesync.log", shim,
                                      {{"UD1_FAIL_FILESYNC", "1"}, {"UD1_FSYNC_MARKER", marker.string()}}));
        check("file sync refusal retains predecessor", r.rc != 0 && fs::exists(marker) && read_file(out) == old, r);
    }
    {
        const fs::path real = base / "real", alias = base / "alias";
        fs::create_directories(real / "child"); fs::create_symlink(real / "child", alias);
        const fs::path direct = real / "trust.txt", aliased = alias / ".." / "trust.txt";
        const fs::path keep1 = base / "keep-first.txt", keep2 = base / "keep-second.txt";
        const fs::path waiting = base / "rename-waiting", release = base / "release";
        const fs::path lock_started = base / "lock-started", lock_acquired = base / "lock-acquired";
        write_file(direct, old); write_file(keep1, firstrow); write_file(keep2, secondrow);
        const Child one = start({"python3", tool.string(), aliased.string(), "--keep", aliased.string(), "--keep", keep1.string()},
                                base / "writer-one.log", shim,
                                {{"UD1_RENAME_WAIT", waiting.string()}, {"UD1_RENAME_RELEASE", release.string()}});
        const bool paused = wait_for(waiting, 5000);
        const Child two = start({"python3", tool.string(), direct.string(), "--keep", direct.string(), "--keep", keep2.string()},
                                base / "writer-two.log", shim,
                                {{"UD1_LOCK_STARTED", lock_started.string()}, {"UD1_LOCK_ACQUIRED", lock_acquired.string()}});
        const bool started = wait_for(lock_started, 5000);
        const bool early = wait_for(lock_acquired, 1000);
        write_file(release, "go\n");
        const Result r1 = finish(one), r2 = finish(two);
        const std::string final = read_file(direct);
        Result both{r2.rc, r1.log + "\nSECOND:\n" + r2.log};
        check("aliased writers serialize and preserve both rows", paused && started && !early && r1.rc == 0 && r2.rc == 0 &&
              final.find(old) != std::string::npos && final.find(firstrow) != std::string::npos &&
              final.find(secondrow) != std::string::npos, both);
    }
    fs::remove_all(base);
    std::cout << "RESULT " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
