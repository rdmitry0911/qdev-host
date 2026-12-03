// SPDX-License-Identifier: GPL-2.0-or-later
// Native CLI test for preflight of a GL package's output namespace.
#include <chrono>
#include <cerrno>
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
constexpr const char* kTar = "/srv/project/apple-virgl-wt-cursor-frame0/evidence/runs/"
                             "hzbp-fwdcap-20261127/bundle/UniqVGPUGL.bundle.tar";
constexpr const char* kSha = "8c5ce2d182c77d2e89e2700eba70b542c5d756137545b5b4efc395a747aecb24";
std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}
void write_file(const std::string& path, const std::string& value) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << value;
    if (!out) std::abort();
}
struct Result { int rc; bool timeout; std::string log; };
Result run(const std::vector<std::string>& command, const std::string& log) {
    const pid_t pid = fork();
    if (pid < 0) return {-1, false, "fork failed"};
    if (pid == 0) {
        const int fd = open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd < 0 || dup2(fd, STDOUT_FILENO) < 0 || dup2(fd, STDERR_FILENO) < 0) _exit(125);
        close(fd);
        setenv("IPSW", "/home/dima/bin/ipsw", 1);
        setenv("PYTHONDONTWRITEBYTECODE", "1", 1);
        std::vector<char*> args;
        for (const auto& arg : command) args.push_back(const_cast<char*>(arg.c_str()));
        args.push_back(nullptr);
        execvp(args[0], args.data());
        _exit(126);
    }
    int status = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    for (;;) {
        const pid_t done = waitpid(pid, &status, WNOHANG);
        if (done == pid) return {WIFEXITED(status) ? WEXITSTATUS(status) : -1, false, read_file(log)};
        if (done < 0 && errno != EINTR) return {-1, false, "waitpid failed"};
        if (std::chrono::steady_clock::now() >= deadline) {
            kill(pid, SIGKILL);  // the tested FIFO blocks after the ipsw helper has returned
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
            return {-1, true, read_file(log)};
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}
}

int main() {
    const char* configured_bin = std::getenv("UNIQVGPU_BIN_DIR");
    const std::string bin = std::filesystem::absolute(configured_bin ? configured_bin : "bin");
    const std::string packager = bin + "/uniq-vgpu-mkbundle";
    const char* tar_override = std::getenv("UNIQVGPU_GL_TAR");
    const std::string tar = tar_override ? tar_override : kTar;
    char tmp[] = "/tmp/gl-output-namespace-XXXXXX";
    if (!mkdtemp(tmp)) return 2;
    const std::string root = tmp, installer = root + "/installer.sh", extra = root + "/extra.txt";
    write_file(installer, "#!/bin/sh\nexit 0\n");
    write_file(extra, "extra\n");
    int n = 0, passed = 0, failed = 0;
    auto execute = [&](const std::string& out, const std::string& rel = "") {
        std::vector<std::string> command{"python3", packager, out, "--name", "test", "--version", "1",
            "--gl-bundle", tar, "--gl-sha", kSha, "--gl-installer", installer};
        if (!rel.empty()) { command.push_back("--extra"); command.push_back(rel + "=" + extra); }
        return run(command, root + "/call-" + std::to_string(++n) + ".log");
    };
    auto check = [&](const std::string& name, bool ok, const Result& result) {
        std::cout << (ok ? "PASS " : "FAIL ") << name << " rc=" << result.rc << " timeout=" << result.timeout << '\n';
        if (ok) ++passed;
        else { ++failed; std::cout << "  " << result.log << '\n'; }
    };
    const std::string ordinary = root + "/ordinary";
    const Result valid = execute(ordinary, "metadata/extra.txt");
    check("ordinary extra", !valid.timeout && valid.rc == 0 &&
          read_file(ordinary + "/metadata/extra.txt") == "extra\n", valid);
    const std::string empty = root + "/empty";
    std::filesystem::create_directories(empty);
    const Result existing_empty = execute(empty);
    check("existing empty directory", !existing_empty.timeout && existing_empty.rc == 0 &&
          std::filesystem::is_regular_file(empty + "/uniq-vgpu-bundle.json"), existing_empty);

    for (const std::string leaf : {"uniq-vgpu-bundle.json", "SHA256SUMS"}) {
        const std::string out = root + "/descendant-" + leaf;
        const Result r = execute(out, leaf + "/child");
        check("reserved descendant " + leaf, !r.timeout && r.rc != 0 &&
              r.log.find("Traceback") == std::string::npos && !std::filesystem::exists(out), r);
        const std::string occupied = root + "/occupied-" + leaf;
        std::filesystem::create_directories(occupied + "/" + leaf);
        write_file(occupied + "/marker", "old\n");
        const Result o = execute(occupied);
        check("reserved directory " + leaf, !o.timeout && o.rc != 0 &&
              o.log.find("Traceback") == std::string::npos && read_file(occupied + "/marker") == "old\n" &&
              !std::filesystem::exists(occupied + "/gl"), o);
    }

    const std::string external = root + "/external", output_link = root + "/output-link";
    std::filesystem::create_directories(external);
    write_file(external + "/marker", "old\n");
    if (symlink(external.c_str(), output_link.c_str()) != 0) return 2;
    const Result linked = execute(output_link);
    check("output root symlink", !linked.timeout && linked.rc != 0 &&
          linked.log.find("Traceback") == std::string::npos && read_file(external + "/marker") == "old\n" &&
          !std::filesystem::exists(external + "/gl"), linked);

    const std::string out = root + "/gl-link", outside = root + "/outside";
    std::filesystem::create_directories(out);
    std::filesystem::create_directories(outside);
    write_file(out + "/uniq-vgpu-bundle.json", "old-manifest\n");
    write_file(outside + "/marker", "old\n");
    if (symlink(outside.c_str(), (out + "/gl").c_str()) != 0) return 2;
    const Result gl_link = execute(out);
    check("GL directory symlink", !gl_link.timeout && gl_link.rc != 0 &&
          gl_link.log.find("Traceback") == std::string::npos && read_file(out + "/uniq-vgpu-bundle.json") == "old-manifest\n" &&
          read_file(outside + "/marker") == "old\n" && !std::filesystem::exists(outside + "/UniqVGPUGL.bundle.tar"), gl_link);

    const std::string gl_file = root + "/gl-file";
    std::filesystem::create_directories(gl_file);
    write_file(gl_file + "/gl", "old-gl\n");
    const Result gl_file_result = execute(gl_file);
    check("GL directory occupied by file", !gl_file_result.timeout && gl_file_result.rc != 0 &&
          gl_file_result.log.find("Traceback") == std::string::npos && read_file(gl_file + "/gl") == "old-gl\n" &&
          !std::filesystem::exists(gl_file + "/uniq-vgpu-bundle.json"), gl_file_result);

    const std::string gl_leaf = root + "/gl-leaf";
    std::filesystem::create_directories(gl_leaf + "/gl/UniqVGPUGL.bundle.tar");
    const Result gl_leaf_result = execute(gl_leaf);
    check("GL tar leaf occupied by directory", !gl_leaf_result.timeout && gl_leaf_result.rc != 0 &&
          gl_leaf_result.log.find("Traceback") == std::string::npos &&
          !std::filesystem::exists(gl_leaf + "/gl/install-gpu-bundle.sh"), gl_leaf_result);

    const std::string extra_parent = root + "/extra-parent";
    std::filesystem::create_directories(extra_parent);
    write_file(extra_parent + "/metadata", "old-metadata\n");
    const Result extra_parent_result = execute(extra_parent, "metadata/extra.txt");
    check("extra parent occupied by file", !extra_parent_result.timeout && extra_parent_result.rc != 0 &&
          extra_parent_result.log.find("Traceback") == std::string::npos &&
          read_file(extra_parent + "/metadata") == "old-metadata\n" &&
          !std::filesystem::exists(extra_parent + "/gl"), extra_parent_result);

    const std::string nested = root + "/nested";
    std::filesystem::create_directories(nested + "/extra");
    if (symlink(outside.c_str(), (nested + "/extra/link").c_str()) != 0) return 2;
    const Result nested_link = execute(nested);
    check("nested directory symlink", !nested_link.timeout && nested_link.rc != 0 &&
          nested_link.log.find("Traceback") == std::string::npos && !std::filesystem::exists(nested + "/gl"), nested_link);

    const std::string fifo_out = root + "/fifo";
    std::filesystem::create_directories(fifo_out);
    write_file(fifo_out + "/marker", "old\n");
    if (mkfifo((fifo_out + "/pipe").c_str(), 0600) != 0) return 2;
    const Result fifo = execute(fifo_out);
    check("existing FIFO", !fifo.timeout && fifo.rc != 0 && fifo.log.find("Traceback") == std::string::npos &&
          read_file(fifo_out + "/marker") == "old\n" && !std::filesystem::exists(fifo_out + "/gl"), fifo);

    std::filesystem::remove_all(root);
    std::cout << "RESULT " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
