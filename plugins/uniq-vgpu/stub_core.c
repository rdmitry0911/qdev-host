/*
 * stub_core.c - TEST ONLY: a uniq-vgpu core (uvg-core.h) without QMetal, for the tier-1 shim tests
 * (shim_core_test.c, UD-1 W6a, FIX_CANDIDATE section 4).  It is a boundary double of the real core, never E2E evidence.
 * It sets up the same guest PCI shape as the real core (106b:eeee, class 03.80, the production pvg-intx.c MSI/INTx
 * resources, a 16 KiB BAR0 registered through the shim's trampoline), serves BAR0 with its own identity, keeps a
 * scanout memfd and one worker thread, and hands its state over through a UVGH record.  Every call it receives is
 * counted in a shared file (UVG_STUB_SHM) under this loaded copy's slot, so the test can see which copy served what.
 *
 * Variants (-D): STUB_ID "A"; STUB_ABI_MAJOR; STUB_SMALL_OPS (ops size below v1); STUB_NO_SYMBOL; STUB_ENVELOPE;
 * STUB_FAIL_CREATE (create from a record refuses); STUB_EXPORT_BUSY (export refuses, -EBUSY); STUB_EXTRA_OPT (exports
 * one more, optional, tag); STUB_EXTRA_MU (exports a must-understand tag the other stubs do not know); STUB_RESIDENT
 * (retire reports residue); STUB_STATIC_TLS (initial-exec TLS: DF_STATIC_TLS, must be refused); STUB_NO_OP (a mandatory
 * op, retire, is NULL: must be refused); STUB_EXPORT_LOST (export passes its point of no return and returns
 * UVG_EXPORT_LOST with a complete record); STUB_EXPORT_DOWN (UVG_EXPORT_LOST with its resources but no record bytes);
 * STUB_NULL_PRIV (the boot creation returns 0 without a device, r4 item 7).
 * The NODELETE variant is stub A linked with -z nodelete (must be refused).
 *
 * BAR0: read 0x0 = 0xC0DE0000 | slot; read 0x4 = scanout inode low 32 bits; write 0x10 = raise one IRQ (latched while
 * quiesced, delivered by resume).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define _GNU_SOURCE
#include "uvg-core.h"
#include "uvg-record.h"
#include "pvg-intx.h"
#include "stub_core_shm.h"
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef STUB_ID
#define STUB_ID "A"
#endif
#ifndef STUB_ABI_MAJOR
#define STUB_ABI_MAJOR UVG_CORE_ABI_MAJOR
#endif
#ifndef STUB_ENVELOPE
#define STUB_ENVELOPE "pvg-envelope-1"
#endif

#define TAG_IDENT   (1u | UVG_TAG_MUST_UNDERSTAND)
#define TAG_STATE   (2u | UVG_TAG_MUST_UNDERSTAND)
#define TAG_EXTRA_OPT 0x70u                          /* optional: a reader that does not know it skips it */
#define TAG_EXTRA_MU  (0x71u | UVG_TAG_MUST_UNDERSTAND)

static stub_shm *shm;
static stub_slot *me;
#ifdef STUB_STATIC_TLS
/* built with -ftls-model=initial-exec: DT_FLAGS DF_STATIC_TLS, a core glibc cannot unload cleanly (D-RELOAD-VKCTX) */
static __thread unsigned stub_tls;
#endif
static int my_cookie;
static const uvg_shim_services *test_saved_services;
static void test_exercise_host_services(void);
static void test_exercise_shim_log(void);

__attribute__((constructor)) static void stub_load(void)
{
    const char *path = getenv("UVG_STUB_SHM");
    int fd;

    if (!path || (fd = open(path, O_RDWR | O_CLOEXEC)) < 0) {
        return;
    }
    shm = mmap(NULL, sizeof(*shm), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (shm == MAP_FAILED) {
        shm = NULL;
        return;
    }
    uint32_t n = __atomic_fetch_add(&shm->next, 1, __ATOMIC_SEQ_CST);
    if (n >= STUB_MAX_SLOTS) {
        return;
    }
    me = &shm->slot[n];
    snprintf(me->id, sizeof(me->id), "%s", STUB_ID);
    me->slot = n;
    me->loaded = 1;
}

__attribute__((destructor)) static void stub_unload(void)
{
    if (me) {
        me->unloaded = 1;
    }
    if (shm) {
        munmap(shm, sizeof(*shm));
    }
}

#define CNT(field) do { if (me) __atomic_add_fetch(&me->field, 1, __ATOMIC_SEQ_CST); } while (0)

typedef struct Stub {
    const uvg_shim_services *svc;
    pthread_mutex_t lock;
    bool quiesced, irq_pending, exported;
    PvgIrqLine line;
    int scan_fd;
    uint8_t *scan_map;
    uint64_t seq, serial;
    uint32_t cursor_px;
    pthread_t worker;
    bool worker_stop;
    pthread_cond_t cond;
    bool pend_irq_at_export;
    pthread_t async_thread;      /* an accepted asynchronous control request, answered before export */
    bool async_live;
    pthread_t watch_thread;
    bool watch_live;
    pthread_t irq_a_thread, irq_b_thread;
    bool irq_a_live, irq_b_live;
} Stub;

static void *stub_worker(void *arg)
{
    Stub *s = arg;

    pthread_mutex_lock(&s->lock);
    while (!s->worker_stop) {
        pthread_cond_wait(&s->cond, &s->lock);
    }
    pthread_mutex_unlock(&s->lock);
    return NULL;
}

static void stub_log(Stub *s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void stub_log(Stub *s, const char *fmt, ...)
{
    char buf[1024];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (s && s->svc && s->svc->host_ops) {
        s->svc->host_ops->log(s->svc->host_ops->host, 2, "[stub %s#%u] %s", STUB_ID, me ? me->slot : 999, buf);
    }
}

static void stub_raise(Stub *s)
{
    bool intx;

    pthread_mutex_lock(&s->lock);
    if (s->quiesced) {
        s->irq_pending = true;
    } else if (pvg_irq_line_raise(&s->line, 0, &intx) == 0) {
        CNT(irq_delivered);
    }
    pthread_mutex_unlock(&s->lock);
}

static void region_cb(void *opaque, const qdp_dma_region *r)
{
    struct stat st = { 0 };
    size_t n;

    (void)opaque;
    if (!me) {
        return;
    }
    if (r->fd >= 0) {
        fstat(r->fd, &st);
    }
    n = strlen(me->replay);
    snprintf(me->replay + n, sizeof(me->replay) - n, "%llx:%llx:%llx:%llx:%llx:%x;", (unsigned long long)r->iova,
             (unsigned long long)r->len, (unsigned long long)st.st_dev, (unsigned long long)st.st_ino,
             (unsigned long long)r->fd_offset, r->prot);
    me->replayed++;
}

static size_t stub_describe(void *priv, uint32_t *tags, size_t max, char *hint, size_t hintlen)
{
    uint32_t mine[] = { TAG_IDENT, TAG_STATE,
#ifdef STUB_EXTRA_OPT
                        TAG_EXTRA_OPT,
#endif
#ifdef STUB_EXTRA_MU
                        TAG_EXTRA_MU,
#endif
    };
    size_t n = sizeof(mine) / sizeof(mine[0]);

    (void)priv;
    CNT(describe);
    for (size_t i = 0; i < n && i < max; i++) {
        tags[i] = mine[i];
    }
    snprintf(hint, hintlen, "stub=%s", STUB_ID);
    return n;
}

static bool stub_knows(uint32_t tag)
{
    uint32_t id = UVG_TAG_ID(tag);

    return id == UVG_TAG_ID(TAG_IDENT) || id == UVG_TAG_ID(TAG_STATE)
#ifdef STUB_EXTRA_OPT
           || id == TAG_EXTRA_OPT
#endif
#ifdef STUB_EXTRA_MU
           || id == UVG_TAG_ID(TAG_EXTRA_MU)
#endif
        ;
}

static int stub_probe(const uvg_shim_services *svc, const char *opts, const char *hint, const uint32_t *tags,
                      size_t ntags, char *why, size_t whylen)
{
    CNT(probe);
    for (size_t i = 0; i < ntags; i++) {
        if ((tags[i] & UVG_TAG_MUST_UNDERSTAND) && !stub_knows(tags[i])) {
            snprintf(why, whylen, "must-understand tag 0x%x is not adoptable by stub %s", tags[i], STUB_ID);
            return -EPROTO;
        }
    }
    if (me) {
        snprintf(me->probe_hint, sizeof(me->probe_hint), "%s|%s", opts ? opts : "", hint ? hint : "");
    }
    return 0;
}

static int stub_scanout_new(Stub *s)
{
    s->scan_fd = memfd_create("stub-scanout", MFD_CLOEXEC);
    if (s->scan_fd < 0 || ftruncate(s->scan_fd, 64 * 64 * 4) < 0) {
        return -errno;
    }
    return 0;
}

static int stub_create(const uvg_shim_services *svc, const uvg_record *rec, void **priv, char *why, size_t whylen)
{
    Stub *s = calloc(1, sizeof(*s));
    int r;

    CNT(create);
    s->svc = svc;
    test_saved_services = svc;
    if (getenv("UVG_TEST_HOSTSERVICE_SETUP")) test_exercise_host_services();
    s->scan_fd = -1;
    pthread_mutex_init(&s->lock, NULL);
    pthread_cond_init(&s->cond, NULL);
    pvg_irq_line_init(&s->line, PVG_IRQ_MODE_AUTO, svc->vfu, svc->host_ops->irq_trigger, svc->host_ops->host);
    if (!rec) {
        /* the guest PCI shape of the real core (uniq-vgpu.c pvg_pci_setup) */
        if (vfu_pci_init(svc->vfu, VFU_PCI_TYPE_EXPRESS, PCI_HEADER_TYPE_NORMAL, 0) < 0) {
            r = -errno;
            goto fail;
        }
        vfu_pci_set_id(svc->vfu, 0x106b, 0xeeee, 0, 0);
        vfu_pci_set_class(svc->vfu, 0x03, 0x80, 0x00);
        r = pvg_irq_line_setup(&s->line, svc->intx_state);
        if (r < 0) {
            goto fail;
        }
        if (vfu_setup_region(svc->vfu, VFU_PCI_DEV_BAR0_REGION_IDX, 16 * 1024, svc->bar0_access,
                             VFU_REGION_FLAG_RW | VFU_REGION_FLAG_MEM, NULL, 0, -1, 0) < 0) {
            r = -errno;
            goto fail;
        }
        r = stub_scanout_new(s);
        if (r) {
            goto fail;
        }
    } else {
        size_t body;
        size_t off = 0;
        uvg_tag_view t;
        bool have_ident = false, have_state = false;

        r = uvg_r_check(rec->bytes, rec->len, &body, why, whylen);
        if (r) {
            goto fail;
        }
        while (uvg_r_next(rec->bytes, body, &off, &t)) {
            if (!stub_knows(t.tag)) {
                if (t.tag & UVG_TAG_MUST_UNDERSTAND) {
                    snprintf(why, whylen, "record carries must-understand tag 0x%x unknown to stub %s", t.tag, STUB_ID);
                    r = -EPROTO;
                    goto fail;
                }
                stub_log(s, "record tag 0x%x unknown to stub %s: optional, skipped", t.tag, STUB_ID);
                if (me) {
                    snprintf(me->skipped, sizeof(me->skipped), "0x%x", t.tag);
                }
                continue;
            }
            if (UVG_TAG_ID(t.tag) == UVG_TAG_ID(TAG_IDENT)) {
                uvg_fields f;
                char id[16], env[64];

                uvg_f_init(&f, &t);
                uvg_f_str(&f, id, sizeof(id));
                uvg_f_str(&f, env, sizeof(env));
                if (strcmp(env, STUB_ENVELOPE)) {
                    snprintf(why, whylen, "record envelope %s, stub %s serves %s", env, STUB_ID, STUB_ENVELOPE);
                    r = -EPROTO;
                    goto fail;
                }
                if (me) {
                    snprintf(me->from, sizeof(me->from), "%s", id);
                }
                have_ident = true;
            } else if (UVG_TAG_ID(t.tag) == UVG_TAG_ID(TAG_STATE)) {
                uvg_fields f;
                uint64_t fdi;

                uvg_f_init(&f, &t);
                s->irq_pending = uvg_f_u64(&f, 0) != 0;
                fdi = uvg_f_u64(&f, UINT64_MAX);
                s->seq = uvg_f_u64(&f, 0);
                s->serial = uvg_f_u64(&f, 0);
                s->line.index = (int)(int64_t)uvg_f_u64(&f, (uint64_t)-1);
                if (fdi >= rec->nfds) {
                    snprintf(why, whylen, "record scanout fd index %llu of %u", (unsigned long long)fdi, rec->nfds);
                    r = -EPROTO;
                    goto fail;
                }
                s->scan_fd = rec->fds[fdi];   /* adopted only if this create succeeds */
                have_state = true;
            }
        }
        if (!have_ident || !have_state) {
            snprintf(why, whylen, "record without IDENT/STATE");
            r = -EPROTO;
            goto fail;
        }
#ifdef STUB_FAIL_CREATE
        snprintf(why, whylen, "stub %s refuses every record (STUB_FAIL_CREATE)", STUB_ID);
        r = -EIO;
        goto fail;
#endif
        svc->region_foreach(region_cb, s);
        s->quiesced = svc->quiesced();
        if (me) {
            me->created_quiesced = s->quiesced;
        }
    }
    s->scan_map = mmap(NULL, 64 * 64 * 4, PROT_READ | PROT_WRITE, MAP_SHARED, s->scan_fd, 0);
    if (s->scan_map == MAP_FAILED) {
        s->scan_map = NULL;
        r = -errno;
        goto fail;
    }
    memset(s->scan_map, STUB_ID[0], 64 * 64 * 4);
    if (pthread_create(&s->worker, NULL, stub_worker, s) != 0) {
        r = -EAGAIN;
        goto fail;
    }
    pthread_setname_np(s->worker, "stub-worker");
    if (me) {
        struct stat st;

        me->alive++;
        if (fstat(s->scan_fd, &st) == 0) {
            me->scan_ino = st.st_ino;
        }
    }
#ifdef STUB_NULL_PRIV
    if (!rec) {
        *priv = NULL;     /* success without a device: the shim must refuse it at boot as at a reload */
        return 0;
    }
#endif
    *priv = s;
    return 0;
fail:
    if (!rec && s->scan_fd >= 0) {
        close(s->scan_fd);
    }
    if (s->scan_map) {
        munmap(s->scan_map, 64 * 64 * 4);
    }
    if (me) {
        me->create_failed++;
    }
    free(s);
    return r;
}

static int stub_export(void *priv, uint32_t flags, uvg_record *out, char *why, size_t whylen)
{
    Stub *s = priv;
    uvg_wbuf w;
    int r;

    CNT(export_calls);
    if (s->watch_live) { pthread_join(s->watch_thread, NULL); s->watch_live = false; }
    if (s->async_live) {                 /* uvg-core.h: every accepted request is answered before export returns */
        pthread_join(s->async_thread, NULL);
        s->async_live = false;
    }
#ifdef STUB_EXPORT_BUSY
    if (getenv("UVG_TEST_HOSTSERVICE_EXPORT_REFUSE")) {
        test_exercise_host_services();
        /* Two additional valid frames and a second cursor update exercise
         * coalescing while the predecessor's service admission is closed. */
        for (unsigned i = 0; i < 2; i++) {
            qdp_frame_info frame = {
                .seq = shm ? __atomic_add_fetch(&shm->service_frame_sequence, 1, __ATOMIC_SEQ_CST) : i + 2,
                .x = i + 1, .w = 1, .h = 1,
            };
            test_saved_services->host_ops->frame_ready(test_saved_services->host_ops->host, &frame);
        }
        test_saved_services->host_ops->cursor_changed(test_saved_services->host_ops->host);
        test_saved_services->host_ops->log(test_saved_services->host_ops->host, 2,
                                           "test closed export log from %s", STUB_ID);
    }
    snprintf(why, whylen, "stub %s refuses to suspend (STUB_EXPORT_BUSY)", STUB_ID);
    return -EBUSY;
#endif
    pthread_mutex_lock(&s->lock);
    s->worker_stop = true;
    pthread_cond_broadcast(&s->cond);
    pthread_mutex_unlock(&s->lock);
    pthread_join(s->worker, NULL);
    if (s->pend_irq_at_export) {
        s->irq_pending = true;   /* as raised by the device during the host's quiesce */
    }
    memset(out, 0, sizeof(*out));
    out->size = sizeof(*out);
    out->owner = &my_cookie;
    uvg_w_init(&w);
    uvg_w_begin(&w, TAG_IDENT);
    uvg_p_str(&w, STUB_ID);
    uvg_p_str(&w, STUB_ENVELOPE);
    uvg_w_end(&w);
    uvg_w_begin(&w, TAG_STATE);
    uvg_p_u64(&w, s->irq_pending);
    uvg_p_u64(&w, 0);              /* fds[0] */
    uvg_p_u64(&w, s->seq);
    uvg_p_u64(&w, s->serial);
    uvg_p_u64(&w, (uint64_t)(int64_t)s->line.index);
    uvg_w_end(&w);
#ifdef STUB_EXTRA_OPT
    uvg_w_tag(&w, TAG_EXTRA_OPT, "extra", 5);
#endif
#ifdef STUB_EXTRA_MU
    uvg_w_tag(&w, TAG_EXTRA_MU, "must", 4);
#endif
    r = uvg_w_finish(&w, &out->bytes, &out->len);
    if (r) {
        return r;
    }
#ifdef STUB_EXPORT_DOWN
    free(out->bytes);              /* past the point of no return: not even a record */
    out->bytes = NULL;
    out->len = 0;
#endif
    out->fds[0] = s->scan_fd;      /* ownership moves to the record */
    out->nfds = 1;
    s->scan_fd = -1;
    s->exported = true;
    if (me) {
        me->records_made++;
        me->alive--;
    }
#if defined(STUB_EXPORT_LOST) || defined(STUB_EXPORT_DOWN)
    snprintf(why, whylen, "stub %s lost the state past its point of no return", STUB_ID);
    return UVG_EXPORT_LOST;
#else
    return 0;
#endif
}

static void stub_free_record(uvg_record *rec)
{
    CNT(free_record_calls);
    if (rec->owner != &my_cookie) {
        CNT(foreign_free);    /* a record this copy did not allocate: the shim broke the allocator rule */
        return;
    }
    if (!rec->adopted) {
        for (uint32_t i = 0; i < rec->nfds; i++) {
            close(rec->fds[i]);
        }
    }
    free(rec->bytes);
    rec->bytes = NULL;
    if (me) {
        me->records_freed++;
    }
}

__attribute__((unused)) static int stub_retire(void *priv)
{
    Stub *s = priv;

    CNT(retire_calls);
#ifdef STUB_RESIDENT
    if (getenv("UVG_TEST_SHIM_SERVICE_LOG")) test_exercise_shim_log();
#endif
    if (s) {
        if (s->scan_map) {
            munmap(s->scan_map, 64 * 64 * 4);
        }
        pthread_mutex_destroy(&s->lock);
        pthread_cond_destroy(&s->cond);
        free(s);
    }
#ifdef STUB_RESIDENT
    return 1;
#else
    return 0;
#endif
}

static void test_exercise_shim_log(void)
{
    if (!test_saved_services || !test_saved_services->log) return;
    if (me) __atomic_add_fetch(&me->shim_log_attempts, 1, __ATOMIC_SEQ_CST);
    test_saved_services->log(2, "TEST shim service log from %s", STUB_ID);
}

/* A test-only retained callback: its attempt bits are independent of whether
 * the shim forwards the four host services to the host double. */
static void test_exercise_host_services(void)
{
    const qdp_host_ops *ops = test_saved_services ? test_saved_services->host_ops : NULL;
    qdp_frame_info frame = { .seq = shm ? __atomic_add_fetch(&shm->service_frame_sequence, 1, __ATOMIC_SEQ_CST) : 1 };
    if (!ops) return;
    if (me) __atomic_or_fetch(&me->service_attempts, 1u, __ATOMIC_SEQ_CST);
    int ir = ops->irq_trigger(ops->host, 0);
    if (me) __atomic_store_n(&me->service_irq_result, ir, __ATOMIC_SEQ_CST);
    if (me) __atomic_or_fetch(&me->service_attempts, 2u, __ATOMIC_SEQ_CST);
    ops->frame_ready(ops->host, &frame);
    if (me) __atomic_or_fetch(&me->service_attempts, 4u, __ATOMIC_SEQ_CST);
    ops->cursor_changed(ops->host);
    if (me) __atomic_or_fetch(&me->service_attempts, 8u, __ATOMIC_SEQ_CST);
    ops->log(ops->host, 2, "test host-service-lifetime callback from %s", STUB_ID);
    if (getenv("UVG_TEST_SHIM_SERVICE_LOG")) test_exercise_shim_log();
}

static void stub_teardown(void *priv)
{
    Stub *s = priv;

    CNT(teardown);
    if (s && s->irq_a_live) { pthread_join(s->irq_a_thread, NULL); s->irq_a_live = false; }
    if (s && s->irq_b_live) { pthread_join(s->irq_b_thread, NULL); s->irq_b_live = false; }
    if (getenv("UVG_TEST_HOSTSERVICE_TEARDOWN")) {
        test_exercise_host_services();
        test_saved_services->host_ops->log(test_saved_services->host_ops->host, 2,
                                           "test teardown log from %s", STUB_ID);
    }
    if (s && !s->exported) {
        pthread_mutex_lock(&s->lock);
        s->worker_stop = true;
        pthread_cond_broadcast(&s->cond);
        pthread_mutex_unlock(&s->lock);
        pthread_join(s->worker, NULL);
    }
}

static ssize_t stub_bar0(void *priv, char *buf, size_t count, loff_t off, bool is_write)
{
    Stub *s = priv;
    uint32_t v = 0;

    CNT(bar0);
#ifdef STUB_STATIC_TLS
    stub_tls++;
#endif
    if (is_write) {
        if (off == 0x10) {
            stub_raise(s);
        }
        return (ssize_t)count;
    }
    if (off == 0) {
        v = 0xC0DE0000u | (me ? me->slot : 0xffff);
    } else if (off == 4 && me) {
        v = (uint32_t)me->scan_ino;
    }
    memset(buf, 0, count);
    memcpy(buf, &v, count < 4 ? count : 4);
    return (ssize_t)count;
}

static void stub_intx(void *priv, uint32_t start, uint32_t count, bool mask)
{
    Stub *s = priv;

    CNT(intx);
    pthread_mutex_lock(&s->lock);
    (void)pvg_irq_line_mask(&s->line, mask, !s->quiesced, NULL);
    pthread_mutex_unlock(&s->lock);
}

static int stub_reset(void *priv, vfu_reset_type_t type)
{
    CNT(reset);
    return type == VFU_RESET_LOST_CONN ? QDP_RESET_EXIT : 0;
}

static int stub_quiesce(void *priv)
{
    Stub *s = priv;

    CNT(quiesce);
    if (me && __atomic_load_n(&me->refuse_quiesce, __ATOMIC_SEQ_CST)) return -EBUSY;
    pthread_mutex_lock(&s->lock);
    s->quiesced = true;
    pthread_mutex_unlock(&s->lock);
    return 0;
}

static void stub_resume(void *priv)
{
    Stub *s = priv;
    bool raise;

    CNT(resume);
    pthread_mutex_lock(&s->lock);
    s->quiesced = false;
    raise = s->irq_pending;
    s->irq_pending = false;
    pthread_mutex_unlock(&s->lock);
    if (raise) {
        stub_raise(s);
    }
}

static void stub_dma_register(void *priv, const qdp_dma_region *r)
{
    CNT(dma_reg);
}

static void stub_dma_unregister(void *priv, const qdp_dma_region *r)
{
    CNT(dma_unreg);
}

static bool stub_get_scanout(void *priv, qdp_scanout *out)
{
    Stub *s = priv;

    CNT(scanout);
    memset(out, 0, sizeof(*out));
    out->fd = s->scan_fd;
    out->enabled = s->scan_fd >= 0;
    out->width = out->height = 64;
    out->stride = 64 * 4;
    out->pixman_format = 0x20020888u;
    return true;
}

static bool stub_get_cursor(void *priv, qdp_cursor *out)
{
    Stub *s = priv;

    CNT(cursor);
    memset(out, 0, sizeof(*out));
    out->visible = true;
    out->width = out->height = 1;
    out->pixels = &s->cursor_px;
    out->serial = s->serial;
    return true;
}

static int stub_ui_info(void *priv, const qdp_ui_info *info)
{
    CNT(ui_info);
    return 0;
}

static int stub_swap(void *priv, const char *arg)
{
    CNT(swap);
    return 0;
}

static int stub_reload_backend(void *priv, const char *path, uint32_t flags)
{
    CNT(reload_backend);
    return strstr(path, "nonexistent") ? -ENOENT : 0;
}

/* Test-only capable core. The badoutcome variants model a completed nested
 * operation whose returned record is missing, malformed or for another id. */
__attribute__((visibility("default")))
int uvg_core_reload_outcome_v1(void *priv, const char *path, uint32_t flags, uint64_t request_id,
                               qdp_reload_outcome_v1 *result)
{
    int r = stub_reload_backend(priv, path, flags);

    stub_log(priv, "outcome-v1 entered %s", path);
    if (!result) return -EINVAL;
    if (strstr(path, "badoutcome-missing")) return r;
    *result = (qdp_reload_outcome_v1){
        .size = sizeof(*result), .version = QDP_RELOAD_OUTCOME_VERSION, .request_id = request_id,
        .attempted = r ? 0u : 1u, .outcome = r ? 0u : QDP_RELOAD_RELOADED,
        .details = (flags & QDP_RELOAD_RESET) ? QDP_RELOAD_DETAIL_RESET : 0,
    };
    if (strstr(path, "badoutcome-malformed")) result->outcome = UINT32_MAX;
    if (strstr(path, "badoutcome-wrong-id")) result->request_id++;
    return r;
}

static const char *stub_report(void *priv, char *buf, size_t len)
{
    CNT(report);
    snprintf(buf, len, "envelope=%s reloads=0 state_handover=1 handover_flush=1 path=stub-%s banner='stub %s'",
             STUB_ENVELOPE, STUB_ID, STUB_ID);
    return buf;
}

typedef struct AsyncReply {
    qdp_control_reply reply;
    unsigned ms;
    char text[64];
} AsyncReply;

static void *async_reply(void *arg)
{
    AsyncReply *a = arg;

    usleep(a->ms * 1000u);
    a->reply.fn(a->reply.host, 0, a->text);
    free(a);
    return NULL;
}

static void *test_async_frame(void *arg)
{
    Stub *s = arg;
    qdp_frame_info frame = { .seq = shm ? __atomic_add_fetch(&shm->service_frame_sequence, 1, __ATOMIC_SEQ_CST) : 1,
                             .x = 11, .w = 1, .h = 1 };
    bool hold_stderr = getenv("UVG_TEST_HOLD_STDERR") != NULL;
    if (hold_stderr) {
        flockfile(stderr);
        if (me) __atomic_store_n(&me->stderr_locked, 1, __ATOMIC_SEQ_CST);
    }
    s->svc->host_ops->frame_ready(s->svc->host_ops->host, &frame);
    if (hold_stderr) funlockfile(stderr);
    if (me) __atomic_store_n(&me->frame_done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}

static void *test_watch_service_close(void *arg)
{
    Stub *s = arg;
    const qdp_host_ops *ops = s->svc->host_ops;
    for (unsigned i = 0; i < 2000; i++) {
        if (ops->irq_trigger(ops->host, 0) < 0) {
            if (me) __atomic_store_n(&me->watch_closed, 1, __ATOMIC_SEQ_CST);
            test_exercise_host_services();
            break;
        }
        usleep(1000);
    }
    if (me) __atomic_store_n(&me->watch_done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}

static void *test_async_irq_a(void *arg)
{
    Stub *s = arg;
    int r = s->svc->host_ops->irq_trigger(s->svc->host_ops->host, 0);
    if (shm) {
        __atomic_store_n(&shm->irq_a_result, r, __ATOMIC_SEQ_CST);
        __atomic_store_n(&shm->irq_a_done, 1, __ATOMIC_SEQ_CST);
    }
    return NULL;
}
static void *test_async_irq_b(void *arg)
{
    Stub *s = arg;
    int r = s->svc->host_ops->irq_trigger(s->svc->host_ops->host, 0);
    if (shm) {
        __atomic_store_n(&shm->irq_b_result, r, __ATOMIC_SEQ_CST);
        __atomic_store_n(&shm->irq_b_done, 1, __ATOMIC_SEQ_CST);
    }
    return NULL;
}

static int stub_control(void *priv, const char *line, uint32_t flags, const qdp_control_reply *reply)
{
    Stub *s = priv;
    char text[256];

    CNT(control);
    if (!strcmp(line, "test-start-irq-a")) {
        if (s->irq_a_live || pthread_create(&s->irq_a_thread, NULL, test_async_irq_a, s) != 0) return -EBUSY;
        s->irq_a_live = true;
        reply->fn(reply->host, 0, "irq a started");
        return 0;
    }
    if (!strcmp(line, "test-start-irq-b")) {
        if (s->irq_b_live || pthread_create(&s->irq_b_thread, NULL, test_async_irq_b, s) != 0) return -EBUSY;
        s->irq_b_live = true;
        reply->fn(reply->host, 0, "irq b started");
        return 0;
    }
    if (!strcmp(line, "test-frame-async")) {
        if (s->async_live || pthread_create(&s->async_thread, NULL, test_async_frame, s) != 0) return -EBUSY;
        s->async_live = true;
        reply->fn(reply->host, 0, "frame started");
        return 0;
    }
    if (!strcmp(line, "test-watch-close")) {
        if (s->watch_live || pthread_create(&s->watch_thread, NULL, test_watch_service_close, s) != 0) return -EBUSY;
        s->watch_live = true;
        reply->fn(reply->host, 0, "close watcher started");
        return 0;
    }
    if (!strcmp(line, "test-host-services")) {
        test_exercise_host_services();
        test_saved_services->host_ops->log(test_saved_services->host_ops->host, 2,
                                           "test live core log from %s", STUB_ID);
        reply->fn(reply->host, 0, "services attempted");
        return 0;
    }
    if (!strcmp(line, "test-core-log")) {
        test_saved_services->host_ops->log(test_saved_services->host_ops->host, 2,
                                           "test nonblocking core log from %s", STUB_ID);
        reply->fn(reply->host, 0, "log attempted");
        return 0;
    }
    if (!strcmp(line, "test-log-burst")) {
        for (unsigned i = 0; i < STUB_LOG_BURST_COUNT; i++) {
            test_saved_services->host_ops->log(test_saved_services->host_ops->host, 0, "test-burst-error %u", i);
            test_saved_services->host_ops->log(test_saved_services->host_ops->host, 2, "test-burst-info %u", i);
        }
        reply->fn(reply->host, 0, "burst attempted");
        return 0;
    }
    if (!strcmp(line, "ident")) {
        snprintf(text, sizeof(text), "id=%s slot=%u from=%s scan_ino=%llu created_quiesced=%u replayed=%u",
                 STUB_ID, me ? me->slot : 999, me ? me->from : "?", me ? (unsigned long long)me->scan_ino : 0ull,
                 me ? me->created_quiesced : 0, me ? me->replayed : 0);
        reply->fn(reply->host, 0, text);
        return 0;
    }
    if (!strcmp(line, "flags")) {
        snprintf(text, sizeof(text), "flags=%u", flags);
        reply->fn(reply->host, 0, text);
        return 0;
    }
    if (!strcmp(line, "pend-irq-at-export")) {
        s->pend_irq_at_export = true;
        reply->fn(reply->host, 0, "armed");
        return 0;
    }
    if (!strncmp(line, "async ", 6)) {
        AsyncReply *a = calloc(1, sizeof(*a));
        pthread_t t;

        a->reply = *reply;
        a->ms = (unsigned)atoi(line + 6);
        snprintf(a->text, sizeof(a->text), "async after %u ms", a->ms);
        if (s->async_live) {
            pthread_join(s->async_thread, NULL);
        }
        pthread_create(&t, NULL, async_reply, a);
        s->async_thread = t;
        s->async_live = true;
        return 0;
    }
    if (!strncmp(line, "big ", 4)) {
        size_t n = (size_t)atoi(line + 4);
        char *big = malloc(n + 1);

        memset(big, 'x', n);
        big[n] = '\0';
        big[n / 2] = '\n';      /* the host must keep it one line */
        reply->fn(reply->host, 0, big);
        free(big);
        return 0;
    }
    if (!strcmp(line, "fail")) {
        reply->fn(reply->host, -EINVAL, "stub failure");
        return 0;
    }
    if (!strcmp(line, "refuse")) {
        return -EOPNOTSUPP;
    }
    if (!strcmp(line, "frame")) {
        qdp_frame_info fi = { .seq = ++s->seq };
        s->svc->host_ops->frame_ready(s->svc->host_ops->host, &fi);
        reply->fn(reply->host, 0, "frame");
        return 0;
    }
    if (!strcmp(line, "cursor")) {
        s->serial++;
        s->cursor_px = 0xff000000u | (uint32_t)s->serial;
        s->svc->host_ops->cursor_changed(s->svc->host_ops->host);
        reply->fn(reply->host, 0, "cursor");
        return 0;
    }
    snprintf(text, sizeof(text), "stub %s: unknown command '%s'", STUB_ID, line);
    reply->fn(reply->host, -EINVAL, text);
    return 0;
}

static const uvg_core_ops stub_ops = {
#ifdef STUB_SMALL_OPS
    .size = offsetof(uvg_core_ops, control),     /* below v1: the shim must refuse it */
#else
    .size = sizeof(uvg_core_ops),
#endif
    .abi_major = STUB_ABI_MAJOR,
    .abi_minor = UVG_CORE_ABI_MINOR,
    .name = "stub-core",
    .build_id = "stub-" STUB_ID,
    .envelope = STUB_ENVELOPE,
    .describe = stub_describe,
    .probe = stub_probe,
    .create = stub_create,
    .export_state = stub_export,
    .free_record = stub_free_record,
#ifdef STUB_NO_OP
    .retire = NULL,
#else
    .retire = stub_retire,
#endif
    .teardown = stub_teardown,
    .bar0_access = stub_bar0,
    .intx_state = stub_intx,
    .reset = stub_reset,
    .quiesce = stub_quiesce,
    .resume = stub_resume,
    .dma_register = stub_dma_register,
    .dma_unregister = stub_dma_unregister,
    .get_scanout = stub_get_scanout,
    .get_cursor = stub_get_cursor,
    .ui_info = stub_ui_info,
    .swap = stub_swap,
    .reload_backend = stub_reload_backend,
    .backend_report = stub_report,
    .control = stub_control,
};

#ifndef STUB_NO_SYMBOL
__attribute__((visibility("default"))) const uvg_core_ops *uvg_core_v1(void)
{
    return &stub_ops;
}
#else
__attribute__((visibility("default"))) const uvg_core_ops *not_a_core(void)
{
    return &stub_ops;
}
#endif
