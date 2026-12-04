/* Owner MAXIN/OVERSIZE check for already byte-counted production service.
 * Sink is the existing native regular-file boundary double; no printf oracle. */
#define main w6_host_async_full_fixture_main
#include "w6_host_async_native_test.c"
#undef main

static unsigned char kept[QDP_HOST_LOG_MAX_INPUT + 2];
static unsigned char received[3][QDP_HOST_LOG_MAX_INPUT + 128];
static size_t received_len[3];
static unsigned frames[3];
static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
static bool read_frames(int fd)
{
    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    bool ok = true;
    if (lseek(fd, 0, SEEK_SET) < 0) return false;
    FILE *f = fdopen(dup(fd), "r");
    if (!f) return false;
    while ((n = getline(&line, &cap, f)) >= 0) {
        char *header, *end, *p;
        int which;
        if (n == 1 && line[0] == '\n') continue;
        if (strstr(line, "core #7 level=1 ")) which = 0;
        else if (strstr(line, "core #7 level=2 ")) which = 1;
        else if (strstr(line, "core #9 level=3 ")) which = 2;
        else { ok = false; break; }
        header = strstr(line, "] ");
        end = strstr(line, " [W6-END]\n");
        if (strncmp(line, "[W6 ", 4) || !header || !end || end + 10 != line + n) { ok = false; break; }
        frames[which]++;
        for (p = header + 2; p < end;) {
            int c = (unsigned char)*p++;
            if (c == '\\') {
                int a, b;
                if (end - p < 3 || *p++ != 'x' || (a = hexval(p[0])) < 0 || (b = hexval(p[1])) < 0) { ok = false; break; }
                c = (a << 4) | b;
                p += 2;
            }
            if (received_len[which] == sizeof(received[which])) { ok = false; break; }
            received[which][received_len[which]++] = (unsigned char)c;
        }
        if (!ok) break;
    }
    free(line);
    fclose(f);
    return ok;
}
static bool submit_until_queued(qdp_host_sink_status_v1 *page, int level, size_t length, uint64_t total)
{
    for (unsigned i = 0; i < 100; i++) {
        int r = submit(page, level, (const char *)kept, length, total);
        if (r == QDP_HOST_LOG_QUEUED) return true;
        if (r != QDP_HOST_LOG_DROPPED) return false;
        usleep(1000);
    }
    return false;
}
static int oversize_scenario(void)
{
    static const char exact[] = " [oversize total=20000]";
    static const char lower[] = " [oversize total>=16385]";
    static const char injected[] = "\n[W6-END]\\text";
    memset(kept, 'K', sizeof(kept));
    memcpy(kept + 100, injected, sizeof(injected) - 1);
    kept[QDP_HOST_LOG_MAX_INPUT] = 'Z';
    if (!start_logger(false)) return 1;
    pthread_mutex_lock(&sink.lock); sink.released = 1; pthread_cond_broadcast(&sink.cond); pthread_mutex_unlock(&sink.lock);
    if (!submit_until_queued(&core_a, 1, QDP_HOST_LOG_MAX_INPUT + 1, 20000) || !wait_terminal(&core_a, 1)) return 1;
    if (!submit_until_queued(&core_a, 2, QDP_HOST_LOG_MAX_INPUT + 1, QDP_HOST_LOG_TOTAL_UNKNOWN) || !wait_terminal(&core_a, 2)) return 1;
    if (!submit_until_queued(&core_b, 3, QDP_HOST_LOG_MAX_INPUT, QDP_HOST_LOG_MAX_INPUT) || !wait_terminal(&core_b, 3)) return 1;
    bool parsed = read_frames(get_int(&sink.observed_fd));
    check(parsed && frames[0] > 1 && frames[1] > 1 && frames[2] > 1,
          "all long records contain complete bounded marked frames");
    check(parsed && received_len[0] == QDP_HOST_LOG_MAX_INPUT + sizeof(exact) - 1 &&
          !memcmp(received[0], kept, QDP_HOST_LOG_MAX_INPUT) &&
          !memcmp(received[0] + QDP_HOST_LOG_MAX_INPUT, exact, sizeof(exact) - 1),
          "trusted total preserves exactly the first 16384 bytes and exact total marker");
    check(parsed && received_len[1] == QDP_HOST_LOG_MAX_INPUT + sizeof(lower) - 1 &&
          !memcmp(received[1], kept, QDP_HOST_LOG_MAX_INPUT) &&
          !memcmp(received[1] + QDP_HOST_LOG_MAX_INPUT, lower, sizeof(lower) - 1),
          "unknown total preserves exactly the first 16384 bytes and lower-bound marker");
    check(parsed && received_len[2] == QDP_HOST_LOG_MAX_INPUT &&
          !memcmp(received[2], kept, QDP_HOST_LOG_MAX_INPUT) && !get_u64(&core_b.oversize[3]),
          "exactly 16384 bytes has no oversize marker or event");
    check(get_u64(&core_a.oversize[1]) == 1 + get_u64(&core_a.admission_dropped[1]) &&
          get_u64(&core_a.oversize[2]) == 1 + get_u64(&core_a.admission_dropped[2]) &&
          get_u64(&core_a.delivered[1]) == 1 && get_u64(&core_a.delivered[2]) == 1,
          "each oversize call, including refused retries, counts once independently of delivery");
    printf("RESULT %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    if (!qdp_host_async_create_v1 || !qdp_host_async_submit_v1) return 1;
    return run_child("byte-counted accepted oversize and boundary", oversize_scenario, SCENARIO_MS) ? 0 : 1;
}
