/* cpu-affinity-test - the device process's CPU set at startup (cpu-affinity.h cpu_affinity_plan, the decision
 * qdev-host.c setup_cpu_affinity applies before any thread exists), on sysfs fixture trees.
 *
 * Contract sources (the oracle; not derived from cpu-affinity.h):
 *   - the rules qdev-host main 1248ff2 setup_cpu_affinity holds (README "CPU placement"): QDEV_CPU_AFFINITY=off
 *     unchanged; =CPULIST that list on any host; a hybrid Intel CPU (/sys/devices/cpu_core/cpus) the P-cores; a
 *     process with fewer CPUs than online keeps its set; the log lines it writes;
 *   - lane L165 (coordinator e36101d5, 2026-12-19): a host whose online CPUs have asymmetric cpu_capacity runs the
 *     device process on the max-capacity CPUs, and on ONE cache group of them when they span several; symmetric or
 *     unknown capacity: unchanged; QDEV_CPU_AFFINITY=cluster applies the group rule on any host (opt-in);
 *   - the measurement behind it: RUN-RECEIPT-ARM64-AFFINITY-AB-M-INTX-R5 (VM102 GravityMark on the X2 Elite laptop):
 *     12-17 (one fast cluster) 3559, 6-17 (both fast clusters) 3429, unpinned 3378-3427;
 *   - Linux sysfs ABI (Documentation/ABI/testing/sysfs-devices-system-cpu, admin-guide/cputopology.rst):
 *     cpu/online and cache/indexN/shared_cpu_list are cpulists, cpuN/cpu_capacity a decimal (the largest CPU 1024),
 *     cache/indexN/{level,type} with type Data / Instruction / Unified, topology/cluster_cpus_list a cpulist;
 *   - fixture data: the X2 Elite laptop's per-cpu.txt / cache-cpufreq-idle.txt (osxpve-handoff vm102-m-intx-r5
 *     results/cpu-topology, SHA256SUMS 87e9431a): cpu0-5 capacity 764 cluster_id 0, cpu6-11 1024 cluster_id 1,
 *     cpu12-17 1024 cluster_id 2; index0 L1 Data, index1 L1 Instruction (per CPU), index2 L2 Unified 0-5 / 6-11 /
 *     12-17; no L3.  cluster_cpus_list was not captured: written here from cluster_id (arch_topology's cluster
 *     siblings are the CPUs of one cluster_id).  The AMD fixture is CT119's own sysfs (Ryzen 9 7950X3D, kernel
 *     7.0.14-pve, read 2026-12-19): cpu_capacity 1024 on all 32, cluster_cpus_list = L2 = the SMT pair (N, N+16),
 *     L3 0-7,16-23 / 8-15,24-31; its container view of cpu/online is 0-2,4-6,9-18,20-31.
 * Fixture trees in a mkdtemp directory under /tmp, removed at the end (QDEV_TEST_KEEP_DIR=1 keeps it). */
#define _GNU_SOURCE
#include "cpu-affinity.h"
#include <errno.h>
#include <ftw.h>
#include <stdarg.h>
#include <sys/stat.h>
#include <unistd.h>

static int checks, failures;
#define CHECK(c, ...) do { checks++; if (c) printf("PASS "); else { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); } \
                           printf(__VA_ARGS__); printf("\n"); } while (0)

static char dir[64];

/* ROOT/REL with the parent directories, one line of content */
static void put(const char *root, const char *rel, const char *fmt, ...)
{
    static char text[32768];   /* the read-boundary fixtures write records past 8 * CPU_SETSIZE bytes */
    char path[512];
    va_list ap;
    snprintf(path, sizeof(path), "%s/%s", root, rel);
    for (char *s = path + strlen(root) + 1; (s = strchr(s, '/')); s++) {
        *s = 0;
        if (mkdir(path, 0755) < 0 && errno != EEXIST) { perror(path); exit(2); }
        *s = '/';
    }
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    FILE *f = fopen(path, "w");
    if (!f || fprintf(f, "%s\n", text) < 0 || fclose(f)) { perror(path); exit(2); }
}

/* a fixture root DIR/NAME (the qdev-host side reads ROOT + "/sys/...") */
static const char *fixture(const char *name)
{
    static char roots[32][128];
    static int n;
    char *r = roots[n++ % 32];
    snprintf(r, sizeof(roots[0]), "%s/%s", dir, name);
    if (mkdir(r, 0755) < 0) { perror(r); exit(2); }
    return r;
}

#define CPU "sys/devices/system/cpu"

/* the X2 Elite laptop; FLAGS drop parts of it */
enum { X2_NO_CAPACITY = 1, X2_NO_CAP_CPU9 = 2, X2_NO_CACHE = 4, X2_NO_CLUSTER = 8, X2_LONG_ONLINE = 16 };
static const char *x2elite(const char *name, int flags)
{
    static const char *grp[3] = { "0-5", "6-11", "12-17" };
    static char longer[16384];
    const char *r = fixture(name);
    if (flags & X2_LONG_ONLINE) {   /* "0-17" then ",17" until past 8 * CPU_SETSIZE bytes: an incomplete read */
        size_t n = (size_t)snprintf(longer, sizeof(longer), "0-17");
        while (n < 9000) n += (size_t)snprintf(longer + n, sizeof(longer) - n, ",17");
        put(r, CPU "/online", "%s", longer);
    } else {
        put(r, CPU "/online", "0-17");
    }
    put(r, CPU "/possible", "0-17");
    for (int c = 0; c < 18; c++) {
        char rel[128];
        int k = c / 6;
        if (!(flags & X2_NO_CAPACITY) && !((flags & X2_NO_CAP_CPU9) && c == 9)) {
            snprintf(rel, sizeof(rel), CPU "/cpu%d/cpu_capacity", c); put(r, rel, "%d", k ? 1024 : 764);
        }
        snprintf(rel, sizeof(rel), CPU "/cpu%d/topology/cluster_id", c); put(r, rel, "%d", k);
        snprintf(rel, sizeof(rel), CPU "/cpu%d/topology/core_cpus_list", c); put(r, rel, "%d", c);
        if (!(flags & X2_NO_CLUSTER)) {
            snprintf(rel, sizeof(rel), CPU "/cpu%d/topology/cluster_cpus_list", c); put(r, rel, "%s", grp[k]);
        }
        if (flags & X2_NO_CACHE) continue;
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index0/level", c); put(r, rel, "1");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index0/type", c); put(r, rel, "Data");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index0/shared_cpu_list", c); put(r, rel, "%d", c);
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index1/level", c); put(r, rel, "1");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index1/type", c); put(r, rel, "Instruction");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index1/shared_cpu_list", c); put(r, rel, "%d", c);
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index2/level", c); put(r, rel, "2");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index2/type", c); put(r, rel, "Unified");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index2/shared_cpu_list", c); put(r, rel, "%s", grp[k]);
    }
    return r;
}

/* x86 with SMT (cpu N and N + cores share a core): L1d/L1i/L2 per core (cluster_cpus_list = the SMT pair, as on
 * x86 where the cluster is the L2 domain), L3 per CCD of CCD_CORES cores; CAP: every cpu_capacity (0: none) */
static const char *x86smt(const char *name, const char *online, int cores, int ccd_cores, int cap)
{
    const char *r = fixture(name);
    int n = 2 * cores;
    put(r, CPU "/online", "%s", online);
    put(r, CPU "/possible", "0-%d", n - 1);
    for (int c = 0; c < n; c++) {
        char rel[128], l3[64];
        int core = c % cores, a = core - core % ccd_cores, b = a + ccd_cores - 1;
        if (ccd_cores == cores) snprintf(l3, sizeof(l3), "0-%d", n - 1);
        else snprintf(l3, sizeof(l3), "%d-%d,%d-%d", a, b, a + cores, b + cores);
        if (cap) { snprintf(rel, sizeof(rel), CPU "/cpu%d/cpu_capacity", c); put(r, rel, "%d", cap); }
        snprintf(rel, sizeof(rel), CPU "/cpu%d/topology/cluster_cpus_list", c); put(r, rel, "%d,%d", core, core + cores);
        snprintf(rel, sizeof(rel), CPU "/cpu%d/topology/core_cpus_list", c); put(r, rel, "%d,%d", core, core + cores);
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index0/level", c); put(r, rel, "1");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index0/type", c); put(r, rel, "Data");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index0/shared_cpu_list", c); put(r, rel, "%d,%d", core, core + cores);
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index1/level", c); put(r, rel, "1");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index1/type", c); put(r, rel, "Instruction");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index1/shared_cpu_list", c); put(r, rel, "%d,%d", core, core + cores);
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index2/level", c); put(r, rel, "2");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index2/type", c); put(r, rel, "Unified");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index2/shared_cpu_list", c); put(r, rel, "%d,%d", core, core + cores);
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index3/level", c); put(r, rel, "3");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index3/type", c); put(r, rel, "Unified");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index3/shared_cpu_list", c); put(r, rel, "%s", l3);
    }
    return r;
}

/* hybrid Intel Alder Lake (i9-12900K): P-cores 0-15 (8 cores x 2 threads, L2 per core), E-cores 16-23 (two modules of
 * four, L2 per module), one L3 0-23; /sys/devices/cpu_core/cpus 0-15.  CAP: write cpu_capacity (P 1024, E 642). */
static const char *hybrid(const char *name, bool cap)
{
    const char *r = fixture(name);
    put(r, "sys/devices/cpu_core/cpus", "0-15");
    put(r, "sys/devices/cpu_atom/cpus", "16-23");
    put(r, CPU "/online", "0-23");
    for (int c = 0; c < 24; c++) {
        char rel[128], l2[32], l1[32];
        if (c < 16) snprintf(l2, sizeof(l2), "%d-%d", c & ~1, c | 1);
        else snprintf(l2, sizeof(l2), "%s", c < 20 ? "16-19" : "20-23");
        if (c < 16) snprintf(l1, sizeof(l1), "%s", l2);   /* a P-core's two threads */
        else snprintf(l1, sizeof(l1), "%d", c);
        if (cap) { snprintf(rel, sizeof(rel), CPU "/cpu%d/cpu_capacity", c); put(r, rel, "%d", c < 16 ? 1024 : 642); }
        snprintf(rel, sizeof(rel), CPU "/cpu%d/topology/cluster_cpus_list", c); put(r, rel, "%s", l2);
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index0/level", c); put(r, rel, "1");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index0/type", c); put(r, rel, "Data");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index0/shared_cpu_list", c); put(r, rel, "%s", l1);
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index1/level", c); put(r, rel, "1");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index1/type", c); put(r, rel, "Instruction");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index1/shared_cpu_list", c); put(r, rel, "%s", l1);
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index2/level", c); put(r, rel, "2");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index2/type", c); put(r, rel, "Unified");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index2/shared_cpu_list", c); put(r, rel, "%s", l2);
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index3/level", c); put(r, rel, "3");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index3/type", c); put(r, rel, "Unified");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index3/shared_cpu_list", c); put(r, rel, "0-23");
    }
    return r;
}

/* arm64 big.LITTLE, no SMT: CAP[c] per CPU (8 CPUs); L2 per cluster L2[c] (NULL: per core); L3 (DSU) L3 or none */
static const char *biglittle(const char *name, const int cap[8], const char *const l2[8], const char *l3)
{
    const char *r = fixture(name);
    put(r, CPU "/online", "0-7");
    for (int c = 0; c < 8; c++) {
        char rel[128], own[8];
        snprintf(own, sizeof(own), "%d", c);
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cpu_capacity", c); put(r, rel, "%d", cap[c]);
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index0/level", c); put(r, rel, "1");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index0/type", c); put(r, rel, "Data");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index0/shared_cpu_list", c); put(r, rel, "%d", c);
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index1/level", c); put(r, rel, "2");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index1/type", c); put(r, rel, "Unified");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index1/shared_cpu_list", c); put(r, rel, "%s", l2 ? l2[c] : own);
        if (l3) {
            snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index2/level", c); put(r, rel, "3");
            snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index2/type", c); put(r, rel, "Unified");
            snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index2/shared_cpu_list", c); put(r, rel, "%s", l3);
        }
    }
    return r;
}

/* "FIRST,FIRST+STEP,..,LAST" (a sparse kernel cpulist) */
static void seq(char *buf, size_t len, int first, int last, int step)
{
    size_t n = 0;
    buf[0] = 0;
    for (int c = first; c <= last && n < len; c += step) n += snprintf(buf + n, len - n, "%s%d", n ? "," : "", c);
}

/* the review case (decision 20261219T173058Z): online = the even CPUs 2..190 (95, a 329-byte record); capacity 1024
 * on 2,4 and 188,190 (one L2 each pair), 512 elsewhere (L2 per core) */
static const char *sparse_online(const char *name)
{
    static char list[4096];
    const char *r = fixture(name);
    seq(list, sizeof(list), 2, 190, 2);
    put(r, CPU "/online", "%s", list);
    for (int c = 2; c <= 190; c += 2) {
        char rel[128], l2[16];
        bool fast = c == 2 || c == 4 || c == 188 || c == 190;
        if (c <= 4) snprintf(l2, sizeof(l2), "2,4");
        else if (c >= 188) snprintf(l2, sizeof(l2), "188,190");
        else snprintf(l2, sizeof(l2), "%d", c);
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cpu_capacity", c); put(r, rel, "%d", fast ? 1024 : 512);
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index0/level", c); put(r, rel, "1");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index0/type", c); put(r, rel, "Data");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index0/shared_cpu_list", c); put(r, rel, "%d", c);
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index1/level", c); put(r, rel, "2");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index1/type", c); put(r, rel, "Unified");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index1/shared_cpu_list", c); put(r, rel, "%s", l2);
    }
    return r;
}

/* a cache-sharing mask across the same boundary: online 0-191, capacity 512 on 0-95 and 1024 on 96-191, L2 per core,
 * two interleaved L3s: the even CPUs 0..190 and the odd CPUs 1..191 (329-byte records).  LONGODD: every odd CPU's L3
 * record is longer than any canonical list of CPU IDs below CPU_SETSIZE (the odd list, then ",191" repeated) */
static const char *interleaved_l3(const char *name, bool longodd)
{
    static char even[4096], odd[4096], longer[16384];
    const char *r = fixture(name);
    seq(even, sizeof(even), 0, 190, 2);
    seq(odd, sizeof(odd), 1, 191, 2);
    size_t n = (size_t)snprintf(longer, sizeof(longer), "%s", odd);
    while (n + 5 < sizeof(longer) && n < 9000) n += (size_t)snprintf(longer + n, sizeof(longer) - n, ",191");
    put(r, CPU "/online", "0-191");
    for (int c = 0; c < 192; c++) {
        char rel[128];
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cpu_capacity", c); put(r, rel, "%d", c < 96 ? 512 : 1024);
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index0/level", c); put(r, rel, "1");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index0/type", c); put(r, rel, "Data");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index0/shared_cpu_list", c); put(r, rel, "%d", c);
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index1/level", c); put(r, rel, "2");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index1/type", c); put(r, rel, "Unified");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index1/shared_cpu_list", c); put(r, rel, "%d", c);
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index2/level", c); put(r, rel, "3");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index2/type", c); put(r, rel, "Unified");
        snprintf(rel, sizeof(rel), CPU "/cpu%d/cache/index2/shared_cpu_list", c);
        put(r, rel, "%s", c % 2 ? (longodd ? longer : odd) : even);
    }
    return r;
}

/* the parser on TEXT: accepted, and then the set it gives as a cpulist in GOT */
static bool parses(const char *text, char *got, size_t len)
{
    cpu_set_t s;
    got[0] = 0;
    if (!cpu_affinity_parse_list(text, &s)) return false;
    cpu_affinity_format_list(&s, got, len);
    return true;
}

typedef struct { bool set; char got[CPU_AFFINITY_TEXT]; cpu_affinity_plan_t p; } outcome_t;

/* the plan for a process on CURLIST (the whole online set unless restricted) with ONLINE CPUs online */
static outcome_t plan(const char *root, const char *env, const char *curlist, long online)
{
    outcome_t o;
    cpu_set_t cur;
    if (!cpu_affinity_parse_list(curlist, &cur)) { fprintf(stderr, "bad fixture cpulist %s\n", curlist); exit(2); }
    cpu_affinity_plan(root, env, &cur, 0, online, &o.p);
    o.set = o.p.set;
    o.got[0] = 0;
    if (o.set) cpu_affinity_format_list(&o.p.want, o.got, sizeof(o.got));
    printf("  [%s env=%s cur=%s] set=%d want=%s why='%s' msg='%s'\n", strrchr(root, '/') + 1, env ? env : "(unset)",
           curlist, o.set, o.got, o.p.why, o.p.msg);
    return o;
}

static int rm_entry(const char *p, const struct stat *s, int t, struct FTW *f)
{
    (void)s; (void)t; (void)f;
    remove(p);
    return 0;
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    snprintf(dir, sizeof(dir), "/tmp/cpu-affinity-test-XXXXXX");
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 2; }
    outcome_t o;

    /* CA-01 the X2 Elite laptop, nothing set: the highest-numbered of the two fast clusters (the measured 12-17) */
    const char *x2 = x2elite("x2elite", 0);
    o = plan(x2, NULL, "0-17", 18);
    CHECK(o.set && !strcmp(o.got, "12-17"), "CA-01 X2 Elite default: 12-17 (got set=%d %s)", o.set, o.got);
    CHECK(!strcmp(o.p.why, "max cpu_capacity 1024, min 764: 6-17; the highest-numbered of 2 L2 groups"),
          "CA-01 the log reason names the capacity, the candidates and the group rule (got '%s')", o.p.why);

    /* CA-02 the same with QDEV_CPU_AFFINITY=cluster: the same set, the opt-in named */
    o = plan(x2, "cluster", "0-17", 18);
    CHECK(o.set && !strcmp(o.got, "12-17"), "CA-02 X2 Elite cluster: 12-17 (got set=%d %s)", o.set, o.got);
    CHECK(!strncmp(o.p.why, "QDEV_CPU_AFFINITY=cluster: ", 27), "CA-02 the reason names the opt-in (got '%s')", o.p.why);

    /* CA-03 already restricted (taskset 0-5, a cgroup cpuset): kept, logged with what the rule would give */
    o = plan(x2, NULL, "0-5", 18);
    CHECK(!o.set, "CA-03 restricted X2 Elite: the set is kept (got set=%d)", o.set);
    CHECK(strstr(o.p.msg, "cpu affinity 0-5 kept (already restricted;") == o.p.msg && strstr(o.p.msg, "12-17"),
          "CA-03 the kept line names the kept set and the rule's set (got '%s')", o.p.msg);

    /* CA-04 QDEV_CPU_AFFINITY=off and =CPULIST win over the rule */
    o = plan(x2, "off", "0-17", 18);
    CHECK(!o.set && !strcmp(o.p.msg, "cpu affinity unchanged (QDEV_CPU_AFFINITY=off)"), "CA-04 off: unchanged (got '%s')", o.p.msg);
    o = plan(x2, "6-11", "0-17", 18);
    CHECK(o.set && !strcmp(o.got, "6-11") && !strcmp(o.p.why, "QDEV_CPU_AFFINITY"), "CA-04 list 6-11: that list (got %s '%s')",
          o.got, o.p.why);
    o = plan(x2, "6-11", "0-5", 18);
    CHECK(o.set && !strcmp(o.got, "6-11"), "CA-04 list on a restricted process: the list (got %s)", o.got);
    o = plan(x2, "1-0", "0-17", 18);
    CHECK(!o.set && !strcmp(o.p.msg, "cpu affinity unchanged: bad cpu list '1-0' (QDEV_CPU_AFFINITY)"),
          "CA-04 a bad list: unchanged, logged (got '%s')", o.p.msg);

    /* CA-05 missing cpu_capacity (all, or one online CPU's): unchanged, nothing logged (as on main) */
    o = plan(x2elite("x2-nocap", X2_NO_CAPACITY), NULL, "0-17", 18);
    CHECK(!o.set && !o.p.msg[0], "CA-05 no cpu_capacity: unchanged, silent (got set=%d '%s')", o.set, o.p.msg);
    o = plan(x2elite("x2-nocap9", X2_NO_CAP_CPU9), NULL, "0-17", 18);
    CHECK(!o.set && !o.p.msg[0], "CA-05 one CPU without cpu_capacity: unchanged, silent (got set=%d '%s')", o.set, o.p.msg);

    /* CA-06 no cacheinfo: the groups are topology/cluster_cpus_list; neither: no split (all max-capacity CPUs) */
    o = plan(x2elite("x2-nocache", X2_NO_CACHE), NULL, "0-17", 18);
    CHECK(o.set && !strcmp(o.got, "12-17") && strstr(o.p.why, "of 2 cluster groups"),
          "CA-06 X2 Elite without cache/: 12-17 by cluster_cpus_list (got %s '%s')", o.got, o.p.why);
    o = plan(x2elite("x2-nogroups", X2_NO_CACHE | X2_NO_CLUSTER), NULL, "0-17", 18);
    CHECK(o.set && !strcmp(o.got, "6-17") && strstr(o.p.why, "cache groups unknown"),
          "CA-06 X2 Elite without cache/ and clusters: all max-capacity CPUs 6-17 (got %s '%s')", o.got, o.p.why);

    /* CA-07 symmetric x86, 16 threads on one L3, cpu_capacity 1024 everywhere (as kernel 7.0 exposes it on x86):
     * unchanged and silent by default; the same without cpu_capacity files (older kernels) */
    const char *sym16 = x86smt("x86-sym16", "0-15", 8, 8, 1024);
    o = plan(sym16, NULL, "0-15", 16);
    CHECK(!o.set && !o.p.msg[0], "CA-07 symmetric 16: unchanged, silent (got set=%d '%s')", o.set, o.p.msg);
    o = plan(x86smt("x86-sym16-nocap", "0-15", 8, 8, 0), NULL, "0-15", 16);
    CHECK(!o.set && !o.p.msg[0], "CA-07 symmetric 16 without cpu_capacity: unchanged, silent (got set=%d '%s')", o.set, o.p.msg);
    /* ... and the opt-in there: one L3 group, so all of them */
    o = plan(sym16, "cluster", "0-15", 16);
    CHECK(o.set && !strcmp(o.got, "0-15") && strstr(o.p.why, "one L3 group"),
          "CA-07 symmetric 16 cluster: one L3 group, 0-15 (got %s '%s')", o.got, o.p.why);

    /* CA-08 symmetric multi-L3 x86 (CT119's 7950X3D, 2 CCDs): unchanged by default; QDEV_CPU_AFFINITY=cluster: one
     * L3 group (the highest-numbered CCD), not one SMT pair (its cluster_cpus_list and L2) */
    const char *amd = x86smt("x86-7950x3d", "0-31", 16, 8, 1024);
    o = plan(amd, NULL, "0-31", 32);
    CHECK(!o.set && !o.p.msg[0], "CA-08 7950X3D default: unchanged, silent (got set=%d '%s')", o.set, o.p.msg);
    o = plan(amd, "cluster", "0-31", 32);
    CHECK(o.set && !strcmp(o.got, "8-15,24-31") && strstr(o.p.why, "of 2 L3 groups"),
          "CA-08 7950X3D cluster: CCD 8-15,24-31 (got %s '%s')", o.got, o.p.why);
    /* CT119's own container view (offline 3,7,8,19): only online CPUs of that CCD */
    const char *amdct = x86smt("x86-7950x3d-ct119", "0-2,4-6,9-18,20-31", 16, 8, 1024);
    o = plan(amdct, "cluster", "0-2,4-6,9-18,20-31", 28);
    CHECK(o.set && !strcmp(o.got, "9-15,24-31"), "CA-08 7950X3D CT119 view cluster: 9-15,24-31 (got %s)", o.got);
    o = plan(amdct, NULL, "0-2,4-6,9-18,20-31", 28);
    CHECK(!o.set && !o.p.msg[0], "CA-08 7950X3D CT119 view default: unchanged, silent (got set=%d '%s')", o.set, o.p.msg);

    /* CA-09 hybrid Intel: the P-core rule as on main (no group split), with or without cpu_capacity files */
    const char *hy = hybrid("intel-hybrid", false), *hycap = hybrid("intel-hybrid-cap", true);
    o = plan(hy, NULL, "0-23", 24);
    CHECK(o.set && !strcmp(o.got, "0-15") && !strcmp(o.p.why, "P-cores, /sys/devices/cpu_core/cpus"),
          "CA-09 hybrid: P-cores 0-15 (got %s '%s')", o.got, o.p.why);
    o = plan(hycap, NULL, "0-23", 24);
    CHECK(o.set && !strcmp(o.got, "0-15") && !strcmp(o.p.why, "P-cores, /sys/devices/cpu_core/cpus"),
          "CA-09 hybrid with asymmetric cpu_capacity: still the P-core rule (got %s '%s')", o.got, o.p.why);
    o = plan(hy, NULL, "0-7", 24);
    CHECK(!o.set && !strcmp(o.p.msg, "cpu affinity 0-7 kept (already restricted; P-cores 0-15)"),
          "CA-09 hybrid restricted: kept, the main line (got '%s')", o.p.msg);
    o = plan(hy, "cluster", "0-23", 24);
    CHECK(o.set && !strcmp(o.got, "0-15") && strstr(o.p.why, "P-cores"),
          "CA-09 hybrid cluster: the P-cores, one L3 group (got %s '%s')", o.got, o.p.why);

    /* CA-10 one cluster has the max capacity: that cluster */
    static const int bl_cap[8] = { 512, 512, 512, 512, 1024, 1024, 1024, 1024 };
    static const char *const bl_l2[8] = { "0-3", "0-3", "0-3", "0-3", "4-7", "4-7", "4-7", "4-7" };
    o = plan(biglittle("arm-bl-l2", bl_cap, bl_l2, NULL), NULL, "0-7", 8);
    CHECK(o.set && !strcmp(o.got, "4-7") && strstr(o.p.why, "one L2 group"),
          "CA-10 big.LITTLE, L2 per cluster: the big cluster 4-7 (got %s '%s')", o.got, o.p.why);
    /* a DSU L3 over both clusters, L2 per core: the last-level group is all of them, no split into single cores */
    o = plan(biglittle("arm-bl-dsu", bl_cap, NULL, "0-7"), NULL, "0-7", 8);
    CHECK(o.set && !strcmp(o.got, "4-7") && strstr(o.p.why, "one L3 group"),
          "CA-10 big.LITTLE with a DSU L3: 4-7, not one core (got %s '%s')", o.got, o.p.why);

    /* CA-11 a single max-capacity CPU (a prime core): unchanged, logged (one CPU for every device thread) */
    static const int prime_cap[8] = { 325, 325, 325, 325, 870, 870, 870, 1024 };
    o = plan(biglittle("arm-prime", prime_cap, NULL, "0-7"), NULL, "0-7", 8);
    CHECK(!o.set && strstr(o.p.msg, "cpu affinity unchanged (") == o.p.msg && strstr(o.p.msg, "one CPU"),
          "CA-11 one prime core: unchanged, logged (got set=%d %s '%s')", o.set, o.got, o.p.msg);

    /* CA-12 the query failed: logged, nothing set (as on main) */
    cpu_affinity_plan(x2, NULL, NULL, EPERM, 18, &o.p);
    CHECK(!o.p.set && !strcmp(o.p.msg, "unable to query cpu affinity: Operation not permitted"),
          "CA-12 no current set: logged, unchanged (got '%s')", o.p.msg);

    /* ---- read boundary (review decision 20261219T173058Z): every sysfs mask is used only from a complete record, over
     * the whole CPU ID range (CPU_SETSIZE); display text is separate from the input. */
    char evens[4096], odds[4096], txt[4096];
    cpu_set_t ex;
    seq(evens, sizeof(evens), 0, 190, 2);
    seq(odds, sizeof(odds), 97, 191, 2);

    /* CA-13 the review's sparse online list: 95 CPUs, 329 bytes; the max-capacity groups 2,4 and 188,190 */
    seq(txt, sizeof(txt), 2, 190, 2);
    o = plan(sparse_online("sparse-online"), NULL, txt, 95);
    CHECK(o.set && !strcmp(o.got, "188,190"), "CA-13 sparse online (2,4,..,190): the highest-numbered group 188,190 (got set=%d %s)",
          o.set, o.got);
    CHECK(!strcmp(o.p.why, "max cpu_capacity 1024, min 512: 2,4,188,190; the highest-numbered of 2 L2 groups"),
          "CA-13 the reason names all four max-capacity CPUs and both groups (got '%s')", o.p.why);

    /* CA-14 a cache-sharing mask across the same boundary: two interleaved L3s of 96 CPUs (329-byte records) */
    o = plan(interleaved_l3("interleaved-l3", false), NULL, "0-191", 192);
    if (!cpu_affinity_parse_list(odds, &ex)) CPU_ZERO(&ex);
    CHECK(o.set && CPU_EQUAL(&o.p.want, &ex), "CA-14 interleaved L3 records: the odd group 97..191 (48 CPUs) (got set=%d %d CPUs %s)",
          o.set, o.set ? CPU_COUNT(&o.p.want) : 0, o.got);
    CHECK(strstr(o.p.why, "the highest-numbered of 2 L3 groups") != NULL, "CA-14 two L3 groups (got '%s')", o.p.why);

    /* CA-15 an incomplete record (longer than any canonical list of CPU IDs below CPU_SETSIZE): unknown, the set
     * unchanged, a line logged; for cpu/online and for a shared_cpu_list */
    o = plan(x2elite("x2-long-online", X2_LONG_ONLINE), NULL, "0-17", 18);
    CHECK(!o.set && strstr(o.p.msg, "cpu affinity unchanged (") == o.p.msg && strstr(o.p.msg, "incomplete") &&
          strstr(o.p.msg, "/sys/devices/system/cpu/online"),
          "CA-15 incomplete cpu/online: unchanged, logged with the record (got set=%d %s '%s')", o.set, o.got, o.p.msg);
    o = plan(interleaved_l3("interleaved-l3-long", true), NULL, "0-191", 192);
    CHECK(!o.set && strstr(o.p.msg, "incomplete") && strstr(o.p.msg, "/cache/index2/shared_cpu_list"),
          "CA-15 incomplete shared_cpu_list: unchanged, logged with the record (got set=%d %s '%s')", o.set, o.got, o.p.msg);

    /* CA-16 the parser: the kernel's cpulist grammar only (decimal IDs, a-b with a <= b, ',' between items, an
     * optional final newline); a trailing comma, an empty item, signs, spaces or IDs >= CPU_SETSIZE are refused */
    static const char *const bad[] = { "0-3,", "0-3,\n", "0,,1", ",0", "0-", "-1", " 1", "+1", "1 ", "1-+3", "1- 3",
                                       "a", "3-1", "1024", "0-1024", "", "\n", "1\n2" };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        char g[64];
        bool ok = parses(bad[i], g, sizeof(g));
        CHECK(!ok, "CA-16 parser refuses '%s' (got %s)", bad[i][0] == '\n' ? "\\n" : bad[i], ok ? g : "refused");
    }
    static const char *const good[][2] = { { "0-3\n", "0-3" }, { "0,2-3,5", "0,2-3,5" }, { "1023", "1023" },
                                           { "5,1-2", "1-2,5" } };
    for (size_t i = 0; i < sizeof(good) / sizeof(good[0]); i++) {
        char g[64];
        bool ok = parses(good[i][0], g, sizeof(g));
        CHECK(ok && !strcmp(g, good[i][1]), "CA-16 parser accepts '%s' as %s (got %s)", good[i][1], good[i][1], ok ? g : "refused");
    }
    o = plan(x2, "0-3,", "0-17", 18);
    CHECK(!o.set && !strcmp(o.p.msg, "cpu affinity unchanged: bad cpu list '0-3,' (QDEV_CPU_AFFINITY)"),
          "CA-16 QDEV_CPU_AFFINITY='0-3,': a bad list (got set=%d %s '%s')", o.set, o.got, o.p.msg);

    /* CA-17 long lists given or read in full: QDEV_CPU_AFFINITY and the P-cores' cpu_core/cpus of 329 bytes set every
     * CPU of the list; the display text is abbreviated ("...") but the mask is not */
    if (!cpu_affinity_parse_list(evens, &ex)) CPU_ZERO(&ex);
    o = plan(x2, evens, "0-17", 18);
    CHECK(o.set && CPU_EQUAL(&o.p.want, &ex), "CA-17 QDEV_CPU_AFFINITY of 96 even CPUs: all 96 (got set=%d %d CPUs)",
          o.set, o.set ? CPU_COUNT(&o.p.want) : 0);
    size_t ln = strlen(o.p.list);
    CHECK(ln >= 3 && !strcmp(o.p.list + ln - 3, "..."), "CA-17 its display text is marked abbreviated (got '%s')", o.p.list);
    const char *hl = fixture("hybrid-long");
    put(hl, "sys/devices/cpu_core/cpus", "%s", evens);
    put(hl, CPU "/online", "0-191");
    o = plan(hl, NULL, "0-191", 192);
    CHECK(o.set && CPU_EQUAL(&o.p.want, &ex) && !strcmp(o.p.why, "P-cores, /sys/devices/cpu_core/cpus"),
          "CA-17 cpu_core/cpus of 96 even CPUs: all 96 P-cores (got set=%d %d CPUs '%s')", o.set,
          o.set ? CPU_COUNT(&o.p.want) : 0, o.p.why);

    /* CA-18 display: a set that does not fit its text buffer ends in "...", one that fits is exact */
    char small[32];
    cpu_affinity_format_list(&ex, small, sizeof(small));
    ln = strlen(small);
    CHECK(ln < sizeof(small) && ln >= 3 && !strcmp(small + ln - 3, "..."), "CA-18 an abbreviated display ends in '...' (got '%s')", small);
    cpu_set_t few;
    if (!cpu_affinity_parse_list("0-3,8", &few)) CPU_ZERO(&few);
    cpu_affinity_format_list(&few, small, sizeof(small));
    CHECK(!strcmp(small, "0-3,8"), "CA-18 a display that fits is exact (got '%s')", small);

    printf("cpu-affinity-test: %d checks, %d failed\n", checks, failures);
    const char *keep = getenv("QDEV_TEST_KEEP_DIR");
    if (keep && *keep && strcmp(keep, "0")) printf("test directory kept: %s\n", dir);
    else if (!strncmp(dir, "/tmp/cpu-affinity-test-", 23) && strlen(dir) == 29) nftw(dir, rm_entry, 16, FTW_DEPTH | FTW_PHYS);
    return failures ? 1 : 0;
}
