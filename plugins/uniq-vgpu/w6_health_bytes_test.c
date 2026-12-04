/* Native health-tap contract for an already qualified kept body. The existing
 * actual-core RED remains the integration oracle; no formatter is substituted. */
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#define TEST_MAX 16384u
extern bool qdp_qmu_health_kept_v1(const void *, size_t, char *, size_t, bool *) __attribute__((weak));
static unsigned char body[TEST_MAX + 32];
static int checks, failures;
static void check(bool passed, const char *what)
{
    printf("%s %s\n", passed ? "PASS" : "FAIL", what);
    ++checks;
    if (!passed) ++failures;
}
int main(void)
{
    static const char restart[] = "gpuRestart";
    static const char banner_text[] = "libmlapi built test-build\nother";
    char banner[32];
    bool hit;
    if (!qdp_qmu_health_kept_v1) {
        fputs("RED: kept-body health service is absent\n", stderr);
        return 1;
    }
    memset(body, 'a', sizeof(body));
    memcpy(body + TEST_MAX - (sizeof(restart) - 1), restart, sizeof(restart) - 1);
    strcpy(banner, "existing"); hit = false;
    check(qdp_qmu_health_kept_v1(body, TEST_MAX, banner, sizeof(banner), &hit) && hit && !strcmp(banner, "existing"),
          "restart marker ending at the last kept byte is classified");
    memset(body, 'a', sizeof(body));
    memcpy(body + TEST_MAX, restart, sizeof(restart) - 1);
    hit = true;
    check(qdp_qmu_health_kept_v1(body, TEST_MAX, banner, sizeof(banner), &hit) && !hit,
          "restart marker beyond the kept boundary is excluded");
    memset(body, 'a', sizeof(body));
    memcpy(body + TEST_MAX - 4, restart, sizeof(restart) - 1);
    hit = true;
    check(qdp_qmu_health_kept_v1(body, TEST_MAX, banner, sizeof(banner), &hit) && !hit,
          "a restart marker crossing the kept boundary is excluded");
    memset(body, 'a', sizeof(body));
    body[4] = 0;
    memcpy(body + 20, "GPU_HANG", 8);
    memcpy(body + 64, banner_text, sizeof(banner_text) - 1);
    hit = false;
    check(qdp_qmu_health_kept_v1(body, TEST_MAX, banner, sizeof(banner), &hit) && hit &&
          !strcmp(banner, "libmlapi built test-build"),
          "the entire kept byte body is scanned, even after NUL, and the banner ends at newline");
    memset(body, 'a', sizeof(body));
    memcpy(body + 7, "gpu_hang", 8);
    memcpy(body + 40, banner_text, sizeof(banner_text) - 1);
    char small[12];
    hit = false;
    check(qdp_qmu_health_kept_v1(body, TEST_MAX, small, sizeof(small), &hit) && hit &&
          !strcmp(small, "libmlapi bu"), "lowercase hang and bounded banner copy retain the source tap");
    strcpy(banner, "unchanged"); hit = true;
    check(!qdp_qmu_health_kept_v1(body, TEST_MAX + 1, banner, sizeof(banner), &hit) && hit &&
          !strcmp(banner, "unchanged"), "unqualified over-limit input is rejected without inventing health");
    printf("RESULT %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
