/* L126 R3 offline harness: a STAND-IN for the VM 102 QEMU process (NOT QEMU).  Started with the fixture showcmd argv
 * (so /proc/<pid>/exe and cmdline are what tuple-check compares); if DBL_QSERIAL is set it serves that unix socket like
 * the PVE serial0 chardev, and SIGUSR1 writes a kernel panic line to the connected reader.
 * Build: cc -O0 -o qemu-system-aarch64 qemu-standin.c */
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>
static volatile int cli = -1;
static void on_usr1(int s) {
    static const char m[] = "panic(cpu 0 caller 0xfffffe0012345678): offline harness panic text\n";
    (void)s;
    if (cli >= 0) write(cli, m, sizeof m - 1);
}
int main(void) {
    const char *p = getenv("DBL_QSERIAL");
    signal(SIGUSR1, on_usr1);
    if (p && *p) {
        int s = socket(AF_UNIX, SOCK_STREAM, 0);
        struct sockaddr_un a = {0};
        a.sun_family = AF_UNIX;
        strncpy(a.sun_path, p, sizeof a.sun_path - 1);
        unlink(p);
        if (s >= 0 && !bind(s, (struct sockaddr *)&a, sizeof a) && !listen(s, 4)) {
            for (;;) {
                int c = accept(s, NULL, NULL);
                if (c >= 0) cli = c;
            }
        }
    }
    for (;;) pause();
}
