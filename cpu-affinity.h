/* cpu-affinity: the device process's CPU set at startup (qdev-host.c setup_cpu_affinity).
 *
 * The decision only: cpu_affinity_plan() reads the kernel's CPU description under a sysfs ROOT ("" in qdev-host: the
 * real /sys; a fixture tree in tools/cpu-affinity-test.c) and returns what to set and the line to log.  qdev-host.c
 * applies it (sched_setaffinity) before any thread exists and logs.  Rules, in this order:
 *   - QDEV_CPU_AFFINITY=off: unchanged;
 *   - QDEV_CPU_AFFINITY=CPULIST: that list on any host (also on an already restricted process);
 *   - a hybrid Intel CPU (/sys/devices/cpu_core/cpus, the P-cores' PMU): the P-cores (as qdev-host main 1248ff2);
 *   - online CPUs with ASYMMETRIC cpu_capacity (cpu/cpuN/cpu_capacity; arm64 big.LITTLE / DynamIQ, e.g. the
 *     Snapdragon X2 Elite: 0-5 764, 6-11 and 12-17 1024): the max-capacity CPUs, and when they span several cache
 *     groups ONE group of them (below);
 *   - symmetric or unknown cpu_capacity (x86 AMD / non-hybrid Intel, also multi-CCD with an L3 per CCD; kernel 7.0
 *     exposes cpu_capacity 1024 on every x86 CPU): unchanged, nothing logged.  Pinning one CCD on x86 is unmeasured
 *     (parity hold, lane L165): QDEV_CPU_AFFINITY=cluster applies the group rule on any host (opt-in, for that
 *     measurement): the P-cores on a hybrid CPU, else the max-capacity CPUs, else every online CPU, then one group.
 * The automatic rules and =cluster leave an already restricted process (taskset, a launcher, a cgroup cpuset: fewer
 * CPUs than online) its set, and leave the set unchanged if the result would be a single CPU (one CPU for every
 * thread of the device; e.g. a phone-class prime core; unmeasured).
 * The cache group of a CPU: the CPUs sharing its last-level cache (the highest cache/indexN level that is not an
 * instruction cache: the per-cluster L2 on the X2 Elite, the per-CCD L3 on AMD), else topology/cluster_cpus_list (no
 * cacheinfo).  Not cluster_cpus_list first: on x86 the cluster is the L2 domain (one SMT pair on AMD Zen), which would
 * pin one core.  The group taken is the highest-numbered one (the group of the highest-numbered candidate):
 * deterministic, away from cpu0 (the boot CPU, where Linux keeps more housekeeping and default IRQ work), and on the X2
 * Elite the measured 12-17 (VM102 GravityMark 3559 vs 3429 on 6-17 and 3378-3427 unpinned; the translate thread moved
 * between the clusters on 6-17).  Every qdev-host of one host takes the same group: give a second instance its own
 * QDEV_CPU_AFFINITY.
 * Header only (the other qdev-host.c test builds include qdev-host.c and need no new object); needs _GNU_SOURCE before
 * the first system header (cpu_set_t).
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef CPU_AFFINITY_H
#define CPU_AFFINITY_H
#include <sched.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CPU_AFFINITY_TEXT 256

typedef struct cpu_affinity_plan {
    bool set;                          /* true: sched_setaffinity(want), then log "cpu affinity <result> (<why>)" */
    cpu_set_t want;
    char list[CPU_AFFINITY_TEXT];      /* set: the list as given or read (the failure line names it) */
    char why[2 * CPU_AFFINITY_TEXT];   /* set: the reason */
    char msg[5 * CPU_AFFINITY_TEXT];   /* !set: the line to log; "" = none (a host the rules do not apply to) */
} cpu_affinity_plan_t;

/* "0-11" / "0-5,8,10-11", the kernel's cpulist format; false if malformed or empty */
static inline bool cpu_affinity_parse_list(const char *s, cpu_set_t *set)
{
    CPU_ZERO(set);
    while (*s && *s != '\n') {
        char *end;
        unsigned long a = strtoul(s, &end, 10), b = a;
        if (end == s) return false;
        if (*end == '-') {
            s = end + 1;
            b = strtoul(s, &end, 10);
            if (end == s || b < a) return false;
        }
        if (b >= CPU_SETSIZE) return false;
        for (unsigned long c = a; c <= b; c++) CPU_SET(c, set);
        s = end;
        if (*s == ',') s++;
        else if (*s && *s != '\n') return false;
    }
    return CPU_COUNT(set) > 0;
}

static inline void cpu_affinity_format_list(const cpu_set_t *set, char *buf, size_t len)
{
    size_t n = 0;
    buf[0] = 0;
    for (int c = 0; c < CPU_SETSIZE && n < len; c++) {
        if (!CPU_ISSET(c, set)) continue;
        int e = c;
        while (e + 1 < CPU_SETSIZE && CPU_ISSET(e + 1, set)) e++;
        if (e > c) n += snprintf(buf + n, len - n, "%s%d-%d", n ? "," : "", c, e);
        else       n += snprintf(buf + n, len - n, "%s%d", n ? "," : "", c);
        c = e;
    }
}

/* the first line of ROOT + PATH without its newline; false if it cannot be opened or is empty */
static inline bool cpu_affinity_read(const char *root, const char *path, char *buf, size_t len)
{
    char full[512];
    if ((size_t)snprintf(full, sizeof(full), "%s%s", root ? root : "", path) >= sizeof(full)) return false;
    FILE *f = fopen(full, "r");
    if (!f) return false;
    bool ok = fgets(buf, (int)len, f) != NULL;
    fclose(f);
    if (ok) buf[strcspn(buf, "\n")] = 0;
    return ok;
}

/* cpu_affinity_read of a printf-formatted PATH */
static inline bool cpu_affinity_readf(const char *root, char *buf, size_t len, const char *fmt, ...)
    __attribute__((format(printf, 4, 5)));
static inline bool cpu_affinity_readf(const char *root, char *buf, size_t len, const char *fmt, ...)
{
    char path[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(path, sizeof(path), fmt, ap);
    va_end(ap);
    return n > 0 && (size_t)n < sizeof(path) && cpu_affinity_read(root, path, buf, len);
}

enum { CPU_AFFINITY_CAP_UNKNOWN, CPU_AFFINITY_CAP_SYMMETRIC, CPU_AFFINITY_CAP_ASYMMETRIC };

/* the online CPUs (*ONLINE; cpu/online) and their cpu_capacity: the max-capacity ones in *FAST, the range in *MIN and
 * *MAX.  UNKNOWN when cpu/online, or the cpu_capacity of any online CPU, cannot be read */
static inline int cpu_affinity_capacity(const char *root, cpu_set_t *online, cpu_set_t *fast, unsigned long *min,
                                        unsigned long *max)
{
    static const char sys[] = "/sys/devices/system/cpu";
    char buf[CPU_AFFINITY_TEXT];
    unsigned long cap[CPU_SETSIZE];

    CPU_ZERO(fast);
    if (!cpu_affinity_readf(root, buf, sizeof(buf), "%s/online", sys) || !cpu_affinity_parse_list(buf, online)) {
        CPU_ZERO(online);
        return CPU_AFFINITY_CAP_UNKNOWN;
    }
    *min = (unsigned long)-1;
    *max = 0;
    for (int c = 0; c < CPU_SETSIZE; c++) {
        char *end;
        if (!CPU_ISSET(c, online)) continue;
        if (!cpu_affinity_readf(root, buf, sizeof(buf), "%s/cpu%d/cpu_capacity", sys, c)) return CPU_AFFINITY_CAP_UNKNOWN;
        cap[c] = strtoul(buf, &end, 10);
        if (end == buf || *end) return CPU_AFFINITY_CAP_UNKNOWN;
        if (cap[c] < *min) *min = cap[c];
        if (cap[c] > *max) *max = cap[c];
    }
    for (int c = 0; c < CPU_SETSIZE; c++)
        if (CPU_ISSET(c, online) && cap[c] == *max) CPU_SET(c, fast);
    return *min == *max ? CPU_AFFINITY_CAP_SYMMETRIC : CPU_AFFINITY_CAP_ASYMMETRIC;
}

/* the cache group of CPU C (see the header comment) in *G with its kind: the cache level (*LEVEL > 0), or 0 for
 * topology/cluster_cpus_list; false if neither can be read */
static inline bool cpu_affinity_group(const char *root, int c, cpu_set_t *g, int *level)
{
    static const char sys[] = "/sys/devices/system/cpu";
    char buf[CPU_AFFINITY_TEXT], type[32];
    int top = 0;

    for (int i = 0; i < 16; i++) {   /* cache/index0.. are numbered without a gap */
        cpu_set_t s;
        if (!cpu_affinity_readf(root, buf, sizeof(buf), "%s/cpu%d/cache/index%d/level", sys, c, i)) break;
        int lv = atoi(buf);
        if (cpu_affinity_readf(root, type, sizeof(type), "%s/cpu%d/cache/index%d/type", sys, c, i) &&
            !strcmp(type, "Instruction")) continue;
        if (lv > top && cpu_affinity_readf(root, buf, sizeof(buf), "%s/cpu%d/cache/index%d/shared_cpu_list", sys, c, i) &&
            cpu_affinity_parse_list(buf, &s)) {
            top = lv;
            *g = s;
        }
    }
    if (top) {
        *level = top;
        return true;
    }
    *level = 0;
    return cpu_affinity_readf(root, buf, sizeof(buf), "%s/cpu%d/topology/cluster_cpus_list", sys, c) &&
           cpu_affinity_parse_list(buf, g);
}

/* CAND split into cache groups: their number (0 if a candidate has no group), the group of the highest-numbered
 * candidate (within CAND) in *PICK, the groups' kind in KIND ("L2", "L3", "cluster"; "cache" if they differ) */
static inline int cpu_affinity_split(const char *root, const cpu_set_t *cand, cpu_set_t *pick, char *kind, size_t klen)
{
    cpu_set_t left = *cand;
    int top = -1, n = 0, kl = -1;
    bool mixed = false;

    for (int c = 0; c < CPU_SETSIZE; c++)
        if (CPU_ISSET(c, cand)) top = c;
    for (int c = 0; c < CPU_SETSIZE; c++) {
        cpu_set_t g;
        int lv;
        if (!CPU_ISSET(c, &left)) continue;
        if (!cpu_affinity_group(root, c, &g, &lv)) return 0;
        CPU_SET(c, &g);
        CPU_AND(&g, &g, cand);
        for (int d = 0; d < CPU_SETSIZE; d++)
            if (CPU_ISSET(d, &g)) CPU_CLR(d, &left);
        if (CPU_ISSET(top, &g)) *pick = g;
        if (kl < 0) kl = lv;
        else if (kl != lv) mixed = true;
        n++;
    }
    if (mixed) snprintf(kind, klen, "cache");
    else if (kl > 0) snprintf(kind, klen, "L%d", kl);
    else snprintf(kind, klen, "cluster");
    return n;
}

/* ROOT: the sysfs root ("" = /sys); ENV: QDEV_CPU_AFFINITY (NULL = unset); CUR: the process's set, NULL if the query
 * failed (with QUERY_ERRNO); ONLINE: the online CPU count (sysconf(_SC_NPROCESSORS_ONLN)). */
static inline void cpu_affinity_plan(const char *root, const char *env, const cpu_set_t *cur, int query_errno,
                                     long online, cpu_affinity_plan_t *p)
{
    const char *why = "QDEV_CPU_AFFINITY", *opt = "";
    char have[CPU_AFFINITY_TEXT], pcores[CPU_AFFINITY_TEXT], from[CPU_AFFINITY_TEXT + 64], kind[16];
    cpu_set_t cand, onl, pick;
    bool cluster = env && !strcmp(env, "cluster");
    int groups;

    memset(p, 0, sizeof(*p));
    if (env && !strcmp(env, "off")) {
        snprintf(p->msg, sizeof(p->msg), "cpu affinity unchanged (QDEV_CPU_AFFINITY=off)");
        return;
    }
    if (!cur) {
        snprintf(p->msg, sizeof(p->msg), "unable to query cpu affinity: %s", strerror(query_errno));
        return;
    }
    cpu_affinity_format_list(cur, have, sizeof(have));
    bool hybrid = cpu_affinity_read(root, "/sys/devices/cpu_core/cpus", pcores, sizeof(pcores));   /* P-cores; only on a hybrid CPU */
    if ((env && *env && !cluster) || (hybrid && !cluster)) {
        if (env && *env) {
            snprintf(p->list, sizeof(p->list), "%s", env);
        } else {
            snprintf(p->list, sizeof(p->list), "%s", pcores);
            if (CPU_COUNT(cur) < online) {
                snprintf(p->msg, sizeof(p->msg), "cpu affinity %s kept (already restricted; P-cores %s)", have, p->list);
                return;
            }
            why = "P-cores, /sys/devices/cpu_core/cpus";
        }
        if (!cpu_affinity_parse_list(p->list, &p->want)) {
            snprintf(p->msg, sizeof(p->msg), "cpu affinity unchanged: bad cpu list '%s' (%s)", p->list, why);
            return;
        }
        snprintf(p->why, sizeof(p->why), "%s", why);
        p->set = true;
        return;
    }

    /* the candidates: the P-cores (=cluster on a hybrid CPU), the max-capacity CPUs, or (=cluster) every online CPU */
    if (cluster) opt = "QDEV_CPU_AFFINITY=cluster: ";
    if (hybrid) {
        if (!cpu_affinity_parse_list(pcores, &cand)) {
            snprintf(p->msg, sizeof(p->msg), "cpu affinity unchanged: bad cpu list '%s' (%sP-cores, /sys/devices/cpu_core/cpus)",
                     pcores, opt);
            return;
        }
        snprintf(from, sizeof(from), "P-cores %s (/sys/devices/cpu_core/cpus)", pcores);
    } else {
        unsigned long min = 0, max = 0;
        int cap = cpu_affinity_capacity(root, &onl, &cand, &min, &max);
        if (cap == CPU_AFFINITY_CAP_ASYMMETRIC) {
            cpu_affinity_format_list(&cand, p->list, sizeof(p->list));
            snprintf(from, sizeof(from), "max cpu_capacity %lu, min %lu: %s", max, min, p->list);
        } else if (!cluster) {
            return;   /* symmetric or unknown capacity: unchanged, nothing logged (as before) */
        } else if (CPU_COUNT(&onl)) {
            cand = onl;
            snprintf(from, sizeof(from), "all %d online cpus (cpu_capacity %s)", CPU_COUNT(&onl),
                     cap == CPU_AFFINITY_CAP_SYMMETRIC ? "symmetric" : "unknown");
        } else {
            cand = *cur;
            snprintf(from, sizeof(from), "the process's cpus %s (cpu/online unknown)", have);
        }
    }

    /* one cache group of them */
    CPU_ZERO(&pick);
    groups = cpu_affinity_split(root, &cand, &pick, kind, sizeof(kind));
    p->want = groups > 1 ? pick : cand;
    if (!groups) snprintf(p->why, sizeof(p->why), "%s%s; cache groups unknown", opt, from);
    else if (groups == 1) snprintf(p->why, sizeof(p->why), "%s%s; one %s group", opt, from, kind);
    else snprintf(p->why, sizeof(p->why), "%s%s; the highest-numbered of %d %s groups", opt, from, groups, kind);
    cpu_affinity_format_list(&p->want, p->list, sizeof(p->list));
    if (CPU_COUNT(&p->want) < 2) {
        snprintf(p->msg, sizeof(p->msg), "cpu affinity unchanged (%s: %s is one CPU, too few for the device's threads)",
                 p->why, p->list);
        return;
    }
    if (CPU_COUNT(cur) < online) {
        snprintf(p->msg, sizeof(p->msg), "cpu affinity %s kept (already restricted; %s would give %s)", have, p->why, p->list);
        return;
    }
    p->set = true;
}
#endif
