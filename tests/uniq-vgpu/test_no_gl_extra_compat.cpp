// SPDX-License-Identifier: GPL-2.0-or-later
// Compare the production no-GL packager with the exact pre-candidate main.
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
struct Result { int rc; std::string log; };
Result run(const std::vector<std::string>& command, const fs::path& log) {
    const pid_t pid = fork();
    if (pid < 0) return {-1, "fork failed"};
    if (pid == 0) {
        const int fd = open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd < 0 || dup2(fd, STDOUT_FILENO) < 0 || dup2(fd, STDERR_FILENO) < 0) _exit(125);
        close(fd);
        setenv("PYTHONDONTWRITEBYTECODE", "1", 1);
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
std::map<std::string, std::string> tree(const fs::path& root) {
    std::map<std::string, std::string> result;
    for (const auto& entry : fs::recursive_directory_iterator(root)) {
        const auto relative = fs::relative(entry.path(), root).string();
        if (entry.is_directory()) result[relative] = "directory";
        else if (entry.is_regular_file()) result[relative] = "file:" + read_file(entry.path());
        else result[relative] = "other";
    }
    return result;
}
}

int main(int argc, char** argv) {
    if (argc != 2) { std::cerr << "usage: test_no_gl_extra_compat BASE_PACKAGER\n"; return 2; }
    const fs::path reference = fs::absolute(argv[1]);
    const char* configured_bin = std::getenv("UNIQVGPU_BIN_DIR");
    const fs::path candidate = fs::absolute(configured_bin ? configured_bin : "bin") / "uniq-vgpu-mkbundle";
    char tmp[] = "/tmp/no-gl-extra-XXXXXX";
    if (!mkdtemp(tmp)) return 2;
    const fs::path base = tmp, source = base / "extra.txt", backing = base / "driver.so";
    write_file(source, "safe legacy extra\n");
    write_file(backing, "test backing bytes\n");
    int passed = 0, failed = 0, serial = 0;
    auto pack = [&](const fs::path& tool, const fs::path& out, const std::string& rel, bool with_backing = false) {
        std::vector<std::string> command{"python3", tool.string(), out.string(), "--name", "test", "--version", "1",
                                         "--envelope", "test-envelope", "--extra", rel + "=" + source.string()};
        if (with_backing) { command.push_back("--backing"); command.push_back(backing.string()); }
        return run(command, base / ("run-" + std::to_string(++serial) + ".log"));
    };
    auto check = [&](const std::string& name, bool ok, const Result& result) {
        std::cout << (ok ? "PASS " : "FAIL ") << name << " rc=" << result.rc << '\n';
        if (ok) ++passed;
        else { ++failed; std::cout << result.log << '\n'; }
    };
    for (const std::string top : {"backing", "kext", "wallpaper", "gl", "metadata"}) {
        const std::string rel = top + "/notes.txt";
        const fs::path refout = base / ("reference-" + top), out = base / ("candidate-" + top);
        const Result before = pack(reference, refout, rel);
        const Result after = pack(candidate, out, rel);
        const bool same = before.rc == 0 && after.rc == 0 && fs::is_directory(refout) && fs::is_directory(out) &&
                          tree(refout) == tree(out) && read_file(out / rel) == "safe legacy extra\n";
        check("unused " + top + " matches main package", same, after);
    }
    for (const std::string rel : {"../outside", "uniq-vgpu-bundle.json/child", "SHA256SUMS/child"}) {
        const fs::path out = base / ("refusal-" + std::to_string(++serial));
        const Result r = pack(candidate, out, rel);
        check("unsafe " + rel + " refuses before output", r.rc != 0 && !fs::exists(out), r);
    }
    {
        const fs::path out = base / "active-backing";
        const Result r = pack(candidate, out, "backing/driver.so", true);
        check("selected backing collision refuses before output", r.rc != 0 && !fs::exists(out), r);
    }
    fs::remove_all(base);
    std::cout << "RESULT " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
