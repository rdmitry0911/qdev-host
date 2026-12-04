/* Loader-scope control for D-INTX-ACK-SOURCE-MERGE.
 *
 * Compile the unmodified production pvg_qmu_vt_bind. The fake DSOs are loader
 * inputs only: their functions are never invoked, no Session is created and
 * no actual private status peer exists. An existing optional getter is a
 * witness for dlsym(handle)'s dependency search, not a claim that the
 * existing guest-RAM peer has a same-image contract or a live defect.
 * A prospective status peer still needs its own real binding/reload tests.
 */
#define _GNU_SOURCE
#include "uniq-vgpu.c"

static unsigned checks, failures;
static void check_contract(bool ok, const char *description)
{
    printf("%s: %s\n", ok ? "PASS" : "FAIL", description);
    ++checks;
    failures += !ok;
}

static void check_image(const char *path, bool expect_same)
{
    void *handle = dlopen(path, RTLD_NOW | RTLD_LOCAL | RTLD_DEEPBIND);
    const char *error = NULL;
    struct pvg_qmu_vt vt = {0};
    Dl_info creator = {0}, getter = {0};
    check_contract(handle != NULL, "fixture DSO opens");
    if (!handle) return;
    bool bound = pvg_qmu_vt_bind(&vt, handle, LM_ID_BASE, &error);
    check_contract(bound, "production vtable binder accepts mandatory fixture symbols");
    if (!bound) { fprintf(stderr, "missing: %s\n", error ? error : "unknown"); dlclose(handle); return; }
    check_contract(vt.create_extended && vt.get_private_guest_ram_region_v1,
                   "creator and the optional getter both resolved");
    bool identified = dladdr((void *)vt.create_extended, &creator) &&
                      dladdr((void *)vt.get_private_guest_ram_region_v1, &getter) &&
                      creator.dli_fbase && getter.dli_fbase;
    check_contract(identified, "dladdr identifies both owning images");
    if (identified) {
        printf("creator=%s getter=%s\n", creator.dli_fname, getter.dli_fname);
        check_contract((creator.dli_fbase == getter.dli_fbase) == expect_same,
                       expect_same ? "direct getter belongs to the creator image" :
                                     "dependency getter does not belong to the creator image");
    }
    dlclose(handle);
}

int main(int argc, char **argv)
{
    if (argc != 3) { fprintf(stderr, "usage: %s dependency-only.so direct.so\n", argv[0]); return 2; }
    check_image(argv[1], false);
    check_image(argv[2], true);
    printf("pvg_intx_binding_scope_test: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
