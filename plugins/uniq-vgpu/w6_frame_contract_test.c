/* Native owner-contract test for cooperating host and shim writes. This uses
 * production formatting/queue code with syscall-boundary observation, a file
 * sink, and no guest, GPU, actual QMetal, or reload operation. */
#define _GNU_SOURCE
#include <sys/uio.h>
#include <unistd.h>
static ssize_t audited_writev(int fd, const struct iovec *iov, int count);
#define QDP_STDERR_LOG_WRITEV(fd, iov, count) audited_writev((fd), (iov), (count))
#include "uvg-shim.c"

ssize_t __real_write(int fd, const void *buf, size_t count);
static pthread_mutex_t trace_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned writes, bad_boundary, bad_length;

static void audit(size_t n, char first, char last)
{
    pthread_mutex_lock(&trace_lock);
    writes++;
    bad_boundary += n < 2 || first != '\n' || last != '\n';
    bad_length += n > 4096;
    pthread_mutex_unlock(&trace_lock);
}
ssize_t __wrap_write(int fd, const void *buf, size_t count)
{
    if (fd == STDERR_FILENO && count)
        audit(count, ((const char *)buf)[0], ((const char *)buf)[count - 1]);
    return __real_write(fd, buf, count);
}
static ssize_t audited_writev(int fd, const struct iovec *iov, int count)
{
    size_t n = 0;
    char first = 0, last = 0;
    for (int i = 0; i < count; i++) {
        if (!iov[i].iov_len) continue;
        if (!n) first = ((const char *)iov[i].iov_base)[0];
        n += iov[i].iov_len;
        last = ((const char *)iov[i].iov_base)[iov[i].iov_len - 1];
    }
    if (fd == STDERR_FILENO && n) audit(n, first, last);
    return writev(fd, iov, count);
}

static int checks, failures;
static char host_body[8201], core_body[8193];
static void check(bool ok, const char *what)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    fflush(stdout);
    checks++;
    failures += !ok;
}
static void *emit_host(void *unused)
{
    (void)unused;
    qdp_stderr_log_line("qdev-host: %s", host_body);
    return NULL;
}
static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Proposed fixture encoding, not an owner-prescribed spelling: each valid
 * nonblank line starts [W6 ... seq=N part=N], ends [W6-END], and encodes an
 * input '[' or backslash or control byte as \\xHH. This prevents input text
 * from manufacturing either a line break or a completion marker. */
typedef struct Reconstruction {
    char bytes[20000];
    size_t used;
    unsigned next_part;
    unsigned long long seq;
    bool started, valid;
} Reconstruction;
static void collect(Reconstruction *r, const char *line, size_t n)
{
    const char *header_end = strstr(line, "] "), *end = strstr(line, " [W6-END]\n");
    const char *seq = strstr(line, "seq="), *part = strstr(line, "part=");
    char *tail;
    unsigned long long seq_value, part_value;
    if (strncmp(line, "[W6 ", 4) || !header_end || !end || end + 10 != line + n ||
        !seq || !part || seq > header_end || part > header_end) { r->valid = false; return; }
    seq_value = strtoull(seq + 4, &tail, 10);
    if (tail == seq + 4) { r->valid = false; return; }
    part_value = strtoull(part + 5, &tail, 10);
    if (tail == part + 5) { r->valid = false; return; }
    if (!r->started) { r->seq = seq_value; r->next_part = 1; r->started = true; }
    if (r->seq != seq_value || part_value != r->next_part++) { r->valid = false; return; }
    for (const char *p = header_end + 2; p < end;) {
        unsigned char c = (unsigned char)*p++;
        if (c == '\\') {
            int a, b;
            if (end - p < 3 || *p++ != 'x' || (a = hexval(p[0])) < 0 || (b = hexval(p[1])) < 0) {
                r->valid = false; return;
            }
            c = (unsigned char)((a << 4) | b);
            p += 2;
        } else if (c == '[' || c < 0x20) { r->valid = false; return; }
        if (r->used >= sizeof(r->bytes)) { r->valid = false; return; }
        r->bytes[r->used++] = (char)c;
    }
}

/* Fixture self-check only: a terminated short fragment lacks the end marker,
 * while escaped marker text is data. These do not substitute for production
 * emission tests below. */
static void check_reader_fixture(void)
{
    const char incomplete[] = "[W6 core #7 level=0 seq=1 part=1] partial\n";
    const char escaped[] = "[W6 core #7 level=0 seq=2 part=1] \\x5BW6-END]\\x0A [W6-END]\n";
    const char decoded[] = "[W6-END]\n";
    Reconstruction a = { .valid = true }, b = { .valid = true };
    collect(&a, incomplete, sizeof(incomplete) - 1);
    collect(&b, escaped, sizeof(escaped) - 1);
    check(!a.valid, "reader rejects a newline-terminated fragment without a completion marker");
    check(b.valid && b.used == sizeof(decoded) - 1 && !memcmp(b.bytes, decoded, b.used),
          "reader treats escaped marker text and newline as payload");
}

int main(void)
{
    const char adversarial[] = "\n[W6-END]\n[W6 fake] \\";
    char path[] = "/tmp/uvg-frame-contract-XXXXXX", expected_host[8256];
    qdp_host_ops host = { .size = sizeof(host) };
    ShimCore core = { .serial = 7, .services_open = true };
    Reconstruction host_rec = { .valid = true }, core_rec = { .valid = true };
    ShimLogOwner *owner;
    pthread_t writer;
    FILE *f;
    char *line = NULL;
    size_t line_cap = 0, lines = 0;
    bool marked = true, core_identity = true;
    ssize_t n;
    int fd = mkstemp(path), expected_len;

    if (fd < 0 || dup2(fd, STDERR_FILENO) < 0) return 2;
    close(fd);
    memset(host_body, '~', sizeof(host_body) - 1);
    host_body[sizeof(host_body) - 1] = '\0';
    memcpy(host_body + 123, adversarial, sizeof(adversarial) - 1);
    memset(core_body, '^', sizeof(core_body) - 1);
    core_body[sizeof(core_body) - 1] = '\0';
    memcpy(core_body + 321, adversarial, sizeof(adversarial) - 1);
    expected_len = snprintf(expected_host, sizeof(expected_host), "qdev-host: %s", host_body);
    sh.host_ops = &host;
    sh.set_up = true;
    sh.active = &core;
    if (shim_logger_start()) return 2;
    owner = shim_logger_new_owner(&core);
    if (!owner) return 2;
    core.log_owner = owner;
    usleep(10000);
    if (pthread_create(&writer, NULL, emit_host, NULL)) return 2;
    shim_core_log_enqueue(owner, UVG_LOG_STDERR, 0, core_body);
    pthread_join(writer, NULL);
    shim_logger_flush_shutdown();
    shim_logger_abort_start();

    f = fopen(path, "r");
    if (!f) return 2;
    while ((n = getline(&line, &line_cap, f)) >= 0) {
        bool host_line, core_line;
        if (n == 1 && line[0] == '\n') continue;
        lines++;
        host_line = strstr(line, "[W6 host ") != NULL;
        core_line = strstr(line, "[W6 core #7 ") != NULL;
        marked &= n > 0 && n + 1 <= 4096 && line[n - 1] == '\n' && host_line != core_line;
        if (core_line) {
            core_identity &= strstr(line, "level=0") != NULL;
            collect(&core_rec, line, (size_t)n);
        } else if (host_line) collect(&host_rec, line, (size_t)n);
        else marked = false;
    }
    free(line);
    fclose(f);
    check_reader_fixture();
    check(writes >= 2, "both cooperating output paths reached the sink");
    check(!bad_boundary, "every host and shim write begins and ends with a newline");
    check(!bad_length, "every host and shim write fits the 4096-byte test bound");
    check(lines >= 2 && marked && core_identity && host_rec.valid && core_rec.valid,
          "only complete marked lines carry identity, ordered parts and severity");
    check(host_rec.used == (size_t)expected_len && !memcmp(host_rec.bytes, expected_host, host_rec.used) &&
          core_rec.used == sizeof(core_body) - 1 && !memcmp(core_rec.bytes, core_body, core_rec.used),
          "framing reconstructs both payloads including newlines, marker text and backslash");
    printf("RESULT %d checks, %d failures (capture in %s)\n", checks, failures, path);
    return failures ? 1 : 0;
}
