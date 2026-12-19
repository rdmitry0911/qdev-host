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
 * Inputs: a sysfs record is used only when read to its end (up to CPU_AFFINITY_RECORD bytes, every canonical cpulist
 * of CPU IDs below CPU_SETSIZE) and, for a mask, only when it is a valid cpulist (cpu_affinity_parse_list: no trailing
 * comma, no empty item, digits only); an incomplete record leaves the set unchanged and is logged.  Lists are parsed
 * from their whole text; log lines show them as display text, abbreviated with "..." (never parsed).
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

#define CPU_AFFINITY_TEXT 256   /* display text only (log lines); never parsed */
/* an input record: a canonical cpulist of CPU IDs below CPU_SETSIZE (each CPU at most once, ascending) takes at most
 * 5 bytes per CPU ("1023," or a share of "a-b,"), so 8 * CPU_SETSIZE holds every one with room; a longer record is
 * incomplete (review decision 20261219T173058Z: the 255-byte fgets prefix of a sparse online list was taken as the
 * list) */
#define CPU_AFFINITY_RECORD (8 * CPU_SETSIZE)

typedef struct cpu_affinity_plan {
    bool set;                          /* true: sched_setaffinity(want), then log "cpu affinity <result> (<why>)" */
    cpu_set_t want;
    char list[CPU_AFFINITY_TEXT];      /* set: the list as given or read, display text (the failure line names it) */
    char why[2 * CPU_AFFINITY_TEXT];   /* set: the reason */
    char msg[5 * CPU_AFFINITY_TEXT];   /* !set: the line to log; "" = none (a host the rules do not apply to) */
} cpu_affinity_plan_t;

/* where the records come from: ROOT ("" = /sys) and the first record that was read incomplete ("" = none) */
typedef struct cpu_affinity_src {
    const char *root;
    char incomplete[CPU_AFFINITY_TEXT];
} cpu_affinity_src_t;

/* one decimal CPU ID below CPU_SETSIZE at *S (digits only: no sign, no space); *S moves past it */
static inline bool cpu_affinity_id(const char **s, unsigned long *v)
{
    const char *p = *s;
    unsigned long x = 0;
    if (*p < '0' || *p > '9') return false;
    for (; *p >= '0' && *p <= '9'; p++) {
        x = x * 10 + (unsigned long)(*p - '0');
        if (x >= CPU_SETSIZE) return false;
    }
    *s = p;
    *v = x;
    return true;
}

/* the kernel's cpulist grammar ("0-11", "0-5,8,10-11"): ITEM (',' ITEM)*, ITEM = ID | ID '-' ID with the first <= the
 * second, IDs decimal below CPU_SETSIZE, then at most one final newline and nothing after it.  false if malformed or
 * empty (a trailing comma, an empty item, a sign or a space included) */
static inline bool cpu_affinity_parse_list(const char *s, cpu_set_t *set)
{
    CPU_ZERO(set);
    for (;;) {
        unsigned long a, b;
        if (!cpu_affinity_id(&s, &a)) return false;
        b = a;
        if (*s == '-') {
            s++;
            if (!cpu_affinity_id(&s, &b) || b < a) return false;
        }
        for (unsigned long c = a; c <= b; c++) CPU_SET(c, set);
        if (*s == ',') {
            s++;
            continue;
        }
        if (*s == '\n') s++;
        return *s == 0;
    }
}

/* SET as a cpulist in BUF, display text: one that does not fit ends in "..." (the mask itself is never cut) */
static inline void cpu_affinity_format_list(const cpu_set_t *set, char *buf, size_t len)
{
    size_t n = 0;
    if (!len) return;
    buf[0] = 0;
    for (int c = 0; c < CPU_SETSIZE; c++) {
        char item[32];
        int e = c, more = 0, k;
        if (!CPU_ISSET(c, set)) continue;
        while (e + 1 < CPU_SETSIZE && CPU_ISSET(e + 1, set)) e++;
        for (int d = e + 1; d < CPU_SETSIZE && !more; d++) more = CPU_ISSET(d, set);
        if (e > c) k = snprintf(item, sizeof(item), "%s%d-%d", n ? "," : "", c, e);
        else       k = snprintf(item, sizeof(item), "%s%d", n ? "," : "", c);
        if (n + (size_t)k + (more ? 3 : 0) >= len) {   /* this item (and room for "..." after it) does not fit */
            if (len > 3) snprintf(buf + (n + 3 < len ? n : len - 4), 4, "...");
            return;
        }
        memcpy(buf + n, item, (size_t)k + 1);
        n += (size_t)k;
        c = e;
    }
}

/* TEXT as display text in DST: one that does not fit ends in "..." */
static inline void cpu_affinity_display(char *dst, size_t len, const char *text)
{
    size_t n = strlen(text);
    if (n < len) {
        memcpy(dst, text, n + 1);
    } else if (len > 3) {
        memcpy(dst, text, len - 4);
        memcpy(dst + len - 4, "...", 4);
    } else if (len) {
        dst[0] = 0;
    }
}

/* the record SRC->root + PATH in BUF (CPU_AFFINITY_RECORD bytes), its one final newline dropped: true only for a
 * complete, non-empty record (the whole file read to its end).  A longer record is noted in SRC->incomplete (the
 * planner then leaves the set unchanged and logs it); an unreadable file or one with a NUL byte is false */
static inline bool cpu_affinity_read(cpu_affinity_src_t *src, const char *path, char *buf)
{
    char full[512];
    if ((size_t)snprintf(full, sizeof(full), "%s%s", src->root ? src->root : "", path) >= sizeof(full)) return false;
    FILE *f = fopen(full, "r");
    if (!f) return false;
    size_t n = fread(buf, 1, CPU_AFFINITY_RECORD - 1, f);
    bool longer = n == CPU_AFFINITY_RECORD - 1 && fgetc(f) != EOF, err = ferror(f) != 0;
    fclose(f);
    buf[n] = 0;
    if (longer) {
        if (!src->incomplete[0]) cpu_affinity_display(src->incomplete, sizeof(src->incomplete), path);
        return false;
    }
    if (err || !n || strlen(buf) != n) return false;
    if (buf[n - 1] == '\n') buf[--n] = 0;
    return n > 0;
}

/* cpu_affinity_read of a printf-formatted PATH */
static inline bool cpu_affinity_readf(cpu_affinity_src_t *src, char *buf, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));
static inline bool cpu_affinity_readf(cpu_affinity_src_t *src, char *buf, const char *fmt, ...)
{
    char path[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(path, sizeof(path), fmt, ap);
    va_end(ap);
    return n > 0 && (size_t)n < sizeof(path) && cpu_affinity_read(src, path, buf);
}

enum { CPU_AFFINITY_CAP_UNKNOWN, CPU_AFFINITY_CAP_SYMMETRIC, CPU_AFFINITY_CAP_ASYMMETRIC };

/* the online CPUs (*ONLINE; cpu/online) and their cpu_capacity: the max-capacity ones in *FAST, the range in *MIN and
 * *MAX.  UNKNOWN when cpu/online, or the cpu_capacity of any online CPU, cannot be read */
static inline int cpu_affinity_capacity(cpu_affinity_src_t *src, cpu_set_t *online, cpu_set_t *fast,
                                        unsigned long *min, unsigned long *max)
{
    static const char sys[] = "/sys/devices/system/cpu";
    char buf[CPU_AFFINITY_RECORD];
    unsigned long cap[CPU_SETSIZE];

    CPU_ZERO(fast);
    if (!cpu_affinity_readf(src, buf, "%s/online", sys) || !cpu_affinity_parse_list(buf, online)) {
        CPU_ZERO(online);
        return CPU_AFFINITY_CAP_UNKNOWN;
    }
    *min = (unsigned long)-1;
    *max = 0;
    for (int c = 0; c < CPU_SETSIZE; c++) {
        char *end;
        if (!CPU_ISSET(c, online)) continue;
        if (!cpu_affinity_readf(src, buf, "%s/cpu%d/cpu_capacity", sys, c)) return CPU_AFFINITY_CAP_UNKNOWN;
        if (buf[0] < '0' || buf[0] > '9') return CPU_AFFINITY_CAP_UNKNOWN;
        cap[c] = strtoul(buf, &end, 10);
        if (*end) return CPU_AFFINITY_CAP_UNKNOWN;
        if (cap[c] < *min) *min = cap[c];
        if (cap[c] > *max) *max = cap[c];
    }
    for (int c = 0; c < CPU_SETSIZE; c++)
        if (CPU_ISSET(c, online) && cap[c] == *max) CPU_SET(c, fast);
    return *min == *max ? CPU_AFFINITY_CAP_SYMMETRIC : CPU_AFFINITY_CAP_ASYMMETRIC;
}

/* the cache group of CPU C (see the header comment) in *G with its kind: the cache level (*LEVEL > 0), or 0 for
 * topology/cluster_cpus_list; false if neither can be read */
static inline bool cpu_affinity_group(cpu_affinity_src_t *src, int c, cpu_set_t *g, int *level)
{
    static const char sys[] = "/sys/devices/system/cpu";
    char buf[CPU_AFFINITY_RECORD];
    int top = 0;

    for (int i = 0; i < 16; i++) {   /* cache/index0.. are numbered without a gap */
        cpu_set_t s;
        if (!cpu_affinity_readf(src, buf, "%s/cpu%d/cache/index%d/level", sys, c, i)) break;
        int lv = atoi(buf);
        if (cpu_affinity_readf(src, buf, "%s/cpu%d/cache/index%d/type", sys, c, i) && !strcmp(buf, "Instruction")) continue;
        if (lv > top && cpu_affinity_readf(src, buf, "%s/cpu%d/cache/index%d/shared_cpu_list", sys, c, i) &&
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
    return cpu_affinity_readf(src, buf, "%s/cpu%d/topology/cluster_cpus_list", sys, c) && cpu_affinity_parse_list(buf, g);
}

/* CAND split into cache groups: their number (0 if a candidate has no group), the group of the highest-numbered
 * candidate (within CAND) in *PICK, the groups' kind in KIND ("L2", "L3", "cluster"; "cache" if they differ) */
static inline int cpu_affinity_split(cpu_affinity_src_t *src, const cpu_set_t *cand, cpu_set_t *pick, char *kind,
                                     size_t klen)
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
        if (!cpu_affinity_group(src, c, &g, &lv)) return 0;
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
    char have[CPU_AFFINITY_TEXT], pcores[CPU_AFFINITY_RECORD], from[CPU_AFFINITY_TEXT + 64], kind[16];
    cpu_affinity_src_t src = { .root = root, .incomplete = "" };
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
    if (env && *env && !cluster) {   /* an explicit list: parsed from the whole text, shown as display text */
        cpu_affinity_display(p->list, sizeof(p->list), env);
        if (!cpu_affinity_parse_list(env, &p->want)) {
            snprintf(p->msg, sizeof(p->msg), "cpu affinity unchanged: bad cpu list '%s' (%s)", p->list, why);
            return;
        }
        snprintf(p->why, sizeof(p->why), "%s", why);
        p->set = true;
        return;
    }
    bool hybrid = cpu_affinity_read(&src, "/sys/devices/cpu_core/cpus", pcores);   /* P-cores; only on a hybrid CPU */
    if (src.incomplete[0]) {
        snprintf(p->msg, sizeof(p->msg), "cpu affinity unchanged (incomplete sysfs record %s: over %d bytes)",
                 src.incomplete, CPU_AFFINITY_RECORD - 1);
        return;
    }
    if (hybrid) cpu_affinity_display(p->list, sizeof(p->list), pcores);
    if (hybrid && !cluster) {
        if (CPU_COUNT(cur) < online) {
            snprintf(p->msg, sizeof(p->msg), "cpu affinity %s kept (already restricted; P-cores %s)", have, p->list);
            return;
        }
        why = "P-cores, /sys/devices/cpu_core/cpus";
        if (!cpu_affinity_parse_list(pcores, &p->want)) {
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
                     p->list, opt);
            return;
        }
        snprintf(from, sizeof(from), "P-cores %s (/sys/devices/cpu_core/cpus)", p->list);
    } else {
        unsigned long min = 0, max = 0;
        int cap = cpu_affinity_capacity(&src, &onl, &cand, &min, &max);
        if (src.incomplete[0]) {
            snprintf(p->msg, sizeof(p->msg), "cpu affinity unchanged (incomplete sysfs record %s: over %d bytes)",
                     src.incomplete, CPU_AFFINITY_RECORD - 1);
            return;
        }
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
    groups = cpu_affinity_split(&src, &cand, &pick, kind, sizeof(kind));
    if (src.incomplete[0]) {
        snprintf(p->msg, sizeof(p->msg), "cpu affinity unchanged (incomplete sysfs record %s: over %d bytes)",
                 src.incomplete, CPU_AFFINITY_RECORD - 1);
        return;
    }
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
