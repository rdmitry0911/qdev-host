/* cpu-affinity: the device process's CPU set at startup (qdev-host.c setup_cpu_affinity).
 *
 * The decision only: cpu_affinity_plan() reads the kernel's CPU description under a sysfs ROOT ("" in qdev-host: the
 * real /sys; a fixture tree in tools/cpu-affinity-test.c) and returns what to set and the line to log.  qdev-host.c
 * applies it (sched_setaffinity) before any thread exists and logs.  Rules:
 *   - QDEV_CPU_AFFINITY=off: unchanged;
 *   - QDEV_CPU_AFFINITY=CPULIST: that list on any host;
 *   - a hybrid Intel CPU (/sys/devices/cpu_core/cpus, the P-cores' PMU): the P-cores, unless the process is already
 *     restricted (taskset, a launcher, a cgroup cpuset: fewer CPUs than online), which keeps its set;
 *   - any other host: unchanged.
 * Header only (the other qdev-host.c test builds include qdev-host.c and need no new object); needs _GNU_SOURCE before
 * the first system header (cpu_set_t).
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef CPU_AFFINITY_H
#define CPU_AFFINITY_H
#include <sched.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CPU_AFFINITY_TEXT 256

typedef struct cpu_affinity_plan {
    bool set;                          /* true: sched_setaffinity(want), then log "cpu affinity <result> (<why>)" */
    cpu_set_t want;
    char list[CPU_AFFINITY_TEXT];      /* set: the list as given or read (the failure line names it) */
    char why[CPU_AFFINITY_TEXT];       /* set: the reason */
    char msg[3 * CPU_AFFINITY_TEXT];   /* !set: the line to log; "" = none (a host the rules do not apply to) */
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

/* ROOT: the sysfs root ("" = /sys); ENV: QDEV_CPU_AFFINITY (NULL = unset); CUR: the process's set, NULL if the query
 * failed (with QUERY_ERRNO); ONLINE: the online CPU count (sysconf(_SC_NPROCESSORS_ONLN)). */
static inline void cpu_affinity_plan(const char *root, const char *env, const cpu_set_t *cur, int query_errno,
                                     long online, cpu_affinity_plan_t *p)
{
    const char *why = "QDEV_CPU_AFFINITY";
    char have[CPU_AFFINITY_TEXT];

    memset(p, 0, sizeof(*p));
    if (env && !strcmp(env, "off")) {
        snprintf(p->msg, sizeof(p->msg), "cpu affinity unchanged (QDEV_CPU_AFFINITY=off)");
        return;
    }
    if (!cur) {
        snprintf(p->msg, sizeof(p->msg), "unable to query cpu affinity: %s", strerror(query_errno));
        return;
    }
    if (env && *env) {
        snprintf(p->list, sizeof(p->list), "%s", env);
    } else {
        if (!cpu_affinity_read(root, "/sys/devices/cpu_core/cpus", p->list, sizeof(p->list))) return;   /* P-cores; only on a hybrid CPU */
        if (CPU_COUNT(cur) < online) {
            cpu_affinity_format_list(cur, have, sizeof(have));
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
}
#endif
