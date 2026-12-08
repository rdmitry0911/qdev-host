/* pvg_export_test - L124 D-UV-TEST-HOOKS-IN-PROD: the production uniq-vgpu.so exports only the plugin entry; the
 * selftest's hooks live in the test-only build (uniq-vgpu-test.so, -DUNIQ_VGPU_TEST_HOOKS) of the same sources.
 *
 * Oracle: qdp.h QDP_PLUGIN_SYMBOL ("qdp_plugin_v1", "kept for every ABI version") is the one symbol the host resolves
 * in a plugin (qdev-host.c load: dlsym(h, QDP_PLUGIN_SYMBOL)); nothing else of the plugin is ABI.  The selftest
 * (--display-ports) resolves uniq_vgpu_test_slot_event and uniq_vgpu_test_fail_slot_replays by dlsym.
 *
 * Reads each .so's ELF .dynsym (the table the dynamic linker and dlsym search) directly - no dlopen, so no libmlapi,
 * Vulkan or GPU.  A symbol is exported when it is defined there (st_shndx != SHN_UNDEF) with GLOBAL, WEAK or
 * GNU_UNIQUE binding.
 *   EXP-01 the production .so exports no uniq_vgpu_test_* symbol (any type)
 *   EXP-02 the production .so exports qdp_plugin_v1 as a global function
 *   EXP-03 the test .so exports uniq_vgpu_test_slot_event and uniq_vgpu_test_fail_slot_replays as global functions
 *   EXP-04 the test .so's exports without uniq_vgpu_test_* are exactly the production .so's (only the hooks differ)
 *   EXP-05 the production .so's exports are exactly { qdp_plugin_v1 }
 * usage: pvg_export_test PRODUCTION.so TEST.so */
#define _GNU_SOURCE
#include <elf.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define HOOK_PREFIX "uniq_vgpu_test_"

typedef struct { char name[128]; unsigned char type, bind; } sym_t;
typedef struct { sym_t s[256]; int n; bool ok; char why[160]; } exports_t;

static unsigned checks, failures;
static void check(bool ok, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void check(bool ok, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("%s ", ok ? "PASS" : "FAIL");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
    checks++;
    failures += !ok;
}

/* the defined dynamic symbols of an ELF64 little-endian shared object */
static void read_exports(const char *path, exports_t *e)
{
    memset(e, 0, sizeof(*e));
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) < 0 || st.st_size < (off_t)sizeof(Elf64_Ehdr)) {
        snprintf(e->why, sizeof(e->why), "cannot read %s", path);
        if (fd >= 0) close(fd);
        return;
    }
    const size_t sz = (size_t)st.st_size;
    const unsigned char *b = mmap(NULL, sz, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (b == MAP_FAILED) { snprintf(e->why, sizeof(e->why), "cannot map %s", path); return; }
    const Elf64_Ehdr *eh = (const Elf64_Ehdr *)b;
    if (memcmp(eh->e_ident, ELFMAG, SELFMAG) || eh->e_ident[EI_CLASS] != ELFCLASS64 || eh->e_type != ET_DYN ||
        eh->e_shentsize != sizeof(Elf64_Shdr) || eh->e_shoff + (size_t)eh->e_shnum * sizeof(Elf64_Shdr) > sz) {
        snprintf(e->why, sizeof(e->why), "%s: not an ELF64 shared object with section headers", path);
        munmap((void *)b, sz);
        return;
    }
    const Elf64_Shdr *sh = (const Elf64_Shdr *)(b + eh->e_shoff);
    int ndynsym = 0;
    for (int i = 0; i < eh->e_shnum; i++) {
        if (sh[i].sh_type != SHT_DYNSYM) continue;
        ndynsym++;
        if (sh[i].sh_link >= eh->e_shnum || sh[i].sh_entsize != sizeof(Elf64_Sym) ||
            sh[i].sh_offset + sh[i].sh_size > sz) continue;
        const Elf64_Shdr *str = &sh[sh[i].sh_link];
        if (str->sh_offset + str->sh_size > sz) continue;
        const Elf64_Sym *sym = (const Elf64_Sym *)(b + sh[i].sh_offset);
        const char *names = (const char *)(b + str->sh_offset);
        for (size_t j = 0; j < sh[i].sh_size / sizeof(Elf64_Sym); j++) {
            const unsigned char bind = ELF64_ST_BIND(sym[j].st_info);
            if (sym[j].st_shndx == SHN_UNDEF || sym[j].st_name >= str->sh_size) continue;
            if (bind != STB_GLOBAL && bind != STB_WEAK && bind != STB_GNU_UNIQUE) continue;
            if (e->n == (int)(sizeof(e->s) / sizeof(e->s[0]))) { snprintf(e->why, sizeof(e->why), "too many"); goto out; }
            snprintf(e->s[e->n].name, sizeof(e->s[e->n].name), "%s", names + sym[j].st_name);
            e->s[e->n].type = ELF64_ST_TYPE(sym[j].st_info);
            e->s[e->n].bind = bind;
            e->n++;
        }
    }
    if (ndynsym == 1) e->ok = true;
    else snprintf(e->why, sizeof(e->why), "%s: %d .dynsym sections", path, ndynsym);
out:
    munmap((void *)b, sz);
}

static const sym_t *find(const exports_t *e, const char *name)
{
    for (int i = 0; i < e->n; i++) if (!strcmp(e->s[i].name, name)) return &e->s[i];
    return NULL;
}
static bool is_hook(const char *name) { return !strncmp(name, HOOK_PREFIX, strlen(HOOK_PREFIX)); }
static bool global_func(const sym_t *s) { return s && s->type == STT_FUNC && s->bind == STB_GLOBAL; }
static void list(const char *what, const exports_t *e)
{
    printf("INFO %s exports (%d):", what, e->n);
    for (int i = 0; i < e->n; i++) printf(" %s", e->s[i].name);
    printf("\n");
}

int main(int argc, char **argv)
{
    if (argc != 3) { fprintf(stderr, "usage: %s PRODUCTION.so TEST.so\n", argv[0]); return 2; }
    static exports_t prod, test;
    read_exports(argv[1], &prod);
    read_exports(argv[2], &test);
    check(prod.ok && test.ok, "both objects read (%s%s%s)", prod.why, prod.why[0] && test.why[0] ? "; " : "", test.why);
    if (!prod.ok || !test.ok) { printf("%u checks, %u failed\n", checks, failures); return 1; }
    list("production", &prod);
    list("test", &test);

    int hooks = 0;
    char first[128] = "";
    for (int i = 0; i < prod.n; i++)
        if (is_hook(prod.s[i].name)) { if (!hooks++) snprintf(first, sizeof(first), "%s", prod.s[i].name); }
    check(hooks == 0, "EXP-01 the production .so exports no " HOOK_PREFIX "* symbol (%d found%s%s)", hooks,
          hooks ? ", first " : "", first);

    check(global_func(find(&prod, "qdp_plugin_v1")), "EXP-02 the production .so exports qdp_plugin_v1 (QDP_PLUGIN_SYMBOL) "
          "as a global function");

    const sym_t *ev = find(&test, "uniq_vgpu_test_slot_event"), *fr = find(&test, "uniq_vgpu_test_fail_slot_replays");
    check(global_func(ev) && global_func(fr), "EXP-03 the test .so exports uniq_vgpu_test_slot_event (%d) and "
          "uniq_vgpu_test_fail_slot_replays (%d) as global functions", global_func(ev), global_func(fr));

    int only_test = 0, only_prod = 0;
    for (int i = 0; i < test.n; i++)
        if (!is_hook(test.s[i].name) && !find(&prod, test.s[i].name)) { printf("INFO only in the test .so: %s\n", test.s[i].name); only_test++; }
    for (int i = 0; i < prod.n; i++)
        if (!is_hook(prod.s[i].name) && !find(&test, prod.s[i].name)) { printf("INFO only in the production .so: %s\n", prod.s[i].name); only_prod++; }
    check(only_test == 0 && only_prod == 0, "EXP-04 apart from " HOOK_PREFIX "*, the test .so exports exactly the "
          "production .so's symbols (%d only in the test .so, %d only in production)", only_test, only_prod);

    check(prod.n == 1 && find(&prod, "qdp_plugin_v1"), "EXP-05 the production .so exports exactly { qdp_plugin_v1 } "
          "(%d export(s))", prod.n);

    printf("%u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
