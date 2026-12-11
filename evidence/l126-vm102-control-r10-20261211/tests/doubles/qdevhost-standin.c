/* L126 R3 offline harness: a STAND-IN for a qdev-host process (NOT qdev-host).  It takes qdev-host's argv, maps the
 * two package members the sequence checks in /proc/<pid>/maps (--plugin and <pkg>/lib/libmlapi.so), binds and listens
 * on --control, and hands the listener to standin-server.py (child) while keeping it open itself, so the listener
 * inode is in this pid's fd table.  TERM ends both.  Build: cc -O0 -DTAG='"A"' -o qdev-host qdevhost-standin.c */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#ifndef TAG
#define TAG "X"
#endif
static volatile const char tag[] = TAG;
static pid_t child;
static const char *ctl;
static void on_term(int s) { (void)s; if (child > 0) kill(child, SIGTERM); unlink(ctl); _exit(0); }
static void *map(const char *p) {
    int fd = open(p, O_RDONLY);
    if (fd < 0) { perror(p); exit(3); }
    void *m = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, fd, 0);
    if (m == MAP_FAILED) { perror(p); exit(3); }
    return m;
}
int main(int argc, char **argv) {
    const char *plugin = NULL, *server = getenv("DBL_SERVER");
    char lib[4096];
    for (int i = 1; i + 1 < argc; i++) {
        if (!strcmp(argv[i], "--plugin")) plugin = argv[i + 1];
        if (!strcmp(argv[i], "--control")) ctl = argv[i + 1];
    }
    if (!plugin || !ctl || !server) { fprintf(stderr, "standin %s: --plugin, --control and DBL_SERVER required\n", tag); return 2; }
    snprintf(lib, sizeof lib, "%s", plugin);
    char *q = strstr(lib, "/qdev/plugins/");
    if (!q) return 2;
    strcpy(q, "/lib/libmlapi.so");
    map(plugin);
    map(lib);
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a = {0};
    a.sun_family = AF_UNIX;
    snprintf(a.sun_path, sizeof a.sun_path, "%s", ctl);
    unlink(ctl);
    if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 16)) { perror("control socket"); return 3; }
    signal(SIGTERM, on_term);
    child = fork();
    if (child == 0) {
        char fd[16];
        snprintf(fd, sizeof fd, "%d", s);
        execlp("python3", "python3", "-I", server, fd, plugin, (char *)NULL);
        _exit(127);
    }
    for (;;) {
        int st;
        if (waitpid(child, &st, 0) == child) { unlink(ctl); return 1; }
    }
}
