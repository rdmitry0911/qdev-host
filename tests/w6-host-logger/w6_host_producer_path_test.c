/* Host-only production producer, bootstrap and exit tests. The test includes
 * the real qdev-host.c so its static LOG path and counters are observed; sink
 * destinations are a temporary regular file or a private pipe, never a guest. */
#define main qdp_host_main_under_test
#include "../../qdev-host.c"
#undef main
#include "../../qdp-log-frame.h"
#include <sys/wait.h>

static int checks, failures;
static void check(bool ok, const char *description)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", description);
    ++checks;
    failures += !ok;
}
static uint64_t counter(const uint64_t *value)
{
    return __atomic_load_n(value, __ATOMIC_ACQUIRE);
}
typedef struct Record {
    unsigned char body[QDP_LOG_RECORD_MAX];
    size_t len;
    unsigned part;
    bool complete;
} Record;

static bool read_records(int fd, Record *records, size_t count)
{
    char *line = NULL;
    size_t capacity = 0;
    ssize_t length;
    bool ok = true;
    if (lseek(fd, 0, SEEK_SET) < 0) return false;
    FILE *f = fdopen(dup(fd), "r");
    if (!f) return false;
    while ((length = getline(&line, &capacity, f)) >= 0) {
        unsigned long long seq;
        unsigned part, more, len, nl;
        int header_len = 0;
        if (length == 1 && line[0] == '\n') continue;
        if (sscanf(line, "[W6 host level=2 seq=%llu part=%u more=%u len=%u nl=%u]%n",
                   &seq, &part, &more, &len, &nl, &header_len) != 5 ||
            !header_len || line[header_len] != ' ' || seq == 0 || seq >= count || more > 1 ||
            len > QDP_LOG_INPUT_MAX || nl > QDP_LOG_INPUT_MAX ||
            (size_t)length != (size_t)header_len + 1 + len + sizeof(" [W6-END]\n") - 1 ||
            memchr(line + header_len + 1, '\n', len) ||
            memcmp(line + header_len + 1 + len, " [W6-END]\n", sizeof(" [W6-END]\n") - 1) ||
            records[seq].len + len + nl > sizeof(records[seq].body) ||
            records[seq].complete || part != ++records[seq].part) { ok = false; break; }
        memcpy(records[seq].body + records[seq].len, line + header_len + 1, len);
        records[seq].len += len;
        memset(records[seq].body + records[seq].len, '\n', nl);
        records[seq].len += nl;
        records[seq].complete = !more;
    }
    free(line);
    fclose(f);
    return ok;
}

static int format_scenario(void)
{
    static char long_text[20001];
    static const char nul_expected[] = "qdev-host: embedded-\0-tail";
    static const char domain_expected[] = "qdev-host: [format outside bounded domain]";
    static const char prefix[] = "qdev-host: ";
    static const char oversize[] = " [oversize total>=16385]";
    Record records[4] = {0};
    FILE *sink = tmpfile();
    if (!sink || dup2(fileno(sink), STDERR_FILENO) < 0) return 1;
    memset(long_text, 'X', sizeof(long_text) - 1);
    host_log_bootstrap();
    LOG("embedded-%c-tail", 0);
    LOG("unsupported %*s", 20000, "x");
    LOG("%s", long_text);
    check(host_logger && !host_log_worker && counter(&host_log_status.accepted[2]) == 2 &&
          counter(&host_log_marker_status.accepted[2]) == 1,
          "production LOG queues complete, domain-marker and oversize records before its worker");
    host_log_activate();
    host_log_finish();
    bool parsed = read_records(fileno(sink), records, 4);
    check(parsed && records[1].complete && records[1].len == sizeof(nul_expected) - 1 &&
          !memcmp(records[1].body, nul_expected, sizeof(nul_expected) - 1),
          "production path preserves embedded NUL and all following kept bytes");
    check(parsed && records[2].complete && records[2].len == sizeof(domain_expected) - 1 &&
          !memcmp(records[2].body, domain_expected, sizeof(domain_expected) - 1) &&
          counter(&host_log_status.domain_dropped[2]) == 1 &&
          counter(&host_log_marker_status.delivered[2]) == 1,
          "out-of-domain input is counted once and its marker uses the selected sink");
    bool long_ok = parsed && records[3].complete && records[3].part > 1 &&
                   records[3].len == QDP_LOG_INPUT_MAX + sizeof(oversize) - 1 &&
                   !memcmp(records[3].body, prefix, sizeof(prefix) - 1) &&
                   !memcmp(records[3].body + sizeof(prefix) - 1, long_text,
                           QDP_LOG_INPUT_MAX - (sizeof(prefix) - 1)) &&
                   !memcmp(records[3].body + QDP_LOG_INPUT_MAX, oversize, sizeof(oversize) - 1);
    check(long_ok && counter(&host_log_status.oversize[2]) == 1 &&
          counter(&host_log_status.delivered[2]) == 2 &&
          counter(&host_log_status.sink_dropped[2]) == 0,
          "production oversize retains the exact bounded prefix and counts one marked loss");
    return failures ? 1 : 0;
}

static int preworker_pipe_scenario(void)
{
    char buffer[1024] = {0}, expected[256];
    int fds[2];
    if (pipe(fds) || dup2(fds[1], STDERR_FILENO) < 0) return 1;
    close(fds[1]);
    fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL) | O_NONBLOCK);
    host_log_bootstrap();
    LOG("preworker-test");
    host_log_finish();
    host_log_finish();
    ssize_t n = read(fds[0], buffer, sizeof(buffer) - 1);
    snprintf(expected, sizeof(expected),
             "[W6 host level=2 seq=1 part=1 more=0 len=%05zu nl=00000] qdev-host: preworker-test [W6-END]\n",
             strlen("qdev-host: preworker-test"));
    check(n > 0 && strstr(buffer, expected) &&
          counter(&host_log_status.delivered[2]) == 1 && counter(&host_log_status.sink_dropped[2]) == 0,
          "pre-worker pipe exit emits one complete frame and a second finish does nothing");
    close(fds[0]);
    return failures ? 1 : 0;
}

static int preworker_file_scenario(void)
{
    struct stat st;
    FILE *sink = tmpfile();
    if (!sink || dup2(fileno(sink), STDERR_FILENO) < 0) return 1;
    host_log_bootstrap();
    LOG("preworker-skipped");
    host_log_finish();
    check(fstat(fileno(sink), &st) == 0 && st.st_size == 0 &&
          counter(&host_log_status.sink_dropped[2]) == 1 && counter(&host_log_status.delivered[2]) == 0,
          "pre-worker regular-file exit skips and counts the original record");
    return failures ? 1 : 0;
}

static bool run_child(const char *name, int (*scenario)(void))
{
    pid_t pid = fork();
    if (pid < 0) return false;
    if (!pid) { alarm(10); _exit(scenario()); }
    int status;
    if (waitpid(pid, &status, 0) != pid) return false;
    bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    printf("%s %s\n", ok ? "PASS" : "FAIL", name);
    return ok;
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    bool a = run_child("production bounded format and selected sink", format_scenario);
    bool b = run_child("production pre-worker pipe exit", preworker_pipe_scenario);
    bool c = run_child("production pre-worker regular-file exit", preworker_file_scenario);
    return a && b && c ? 0 : 1;
}
