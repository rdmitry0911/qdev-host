/*
 * uvg-elf.c - see uvg-elf.h.  Plain C, libc only (it is linked into the frozen shim).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define _GNU_SOURCE
#include "uvg-elf.h"
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <dlfcn.h>
#include <link.h>
#include <inttypes.h>
#include <unistd.h>

#if defined(__x86_64__)
#define UVG_ELF_MACHINE EM_X86_64
#elif defined(__aarch64__)
#define UVG_ELF_MACHINE EM_AARCH64
#else
#error "uvg-elf: unknown host machine"
#endif
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define UVG_ELF_DATA ELFDATA2LSB
#else
#define UVG_ELF_DATA ELFDATA2MSB
#endif

/* [off, off + len) inside size, without wrap-around */
static bool in_file(uint64_t off, uint64_t len, uint64_t size)
{
    return off <= size && len <= size - off;
}

#define BAD(...) do { snprintf(detail, sizeof(detail), __VA_ARGS__); rc = -ENOEXEC; goto malformed; } while (0)

bool uvg_elf_handle_is_file(void *handle, int fd)
{
    struct link_map *lm = NULL;
    struct stat st;
    uintptr_t at;
    FILE *f;
    char line[4352];
    bool hit = false;

    if (!handle || fd < 0 || fstat(fd, &st) != 0 || dlinfo(handle, RTLD_DI_LINKMAP, &lm) != 0 || !lm || !lm->l_ld) {
        return false;
    }
    at = (uintptr_t)lm->l_ld;           /* the object's dynamic section: inside one of its own file mappings */
    f = fopen("/proc/self/maps", "re");
    if (!f) {
        return false;
    }
    while (fgets(line, sizeof(line), f)) {
        unsigned long long lo, hi, ino;
        unsigned maj, mnr;

        if (sscanf(line, "%llx-%llx %*s %*s %x:%x %llu", &lo, &hi, &maj, &mnr, &ino) == 5 && at >= lo && at < hi) {
            hit = maj == major(st.st_dev) && mnr == minor(st.st_dev) && ino == (unsigned long long)st.st_ino;
            break;
        }
    }
    fclose(f);
    return hit;
}

int uvg_elf_private_copy(const char *src, const char *tag, const char *new_soname, bool refuse_unloadable, char *out,
                         size_t outsz, int *fd_out, uvg_elf_info *info, char *why, size_t whylen)
{
    return uvg_elf_private_copy_fd(-1, src, tag, new_soname, refuse_unloadable, out, outsz, fd_out, info, why, whylen);
}

int uvg_elf_private_copy_fd(int src_fd, const char *src, const char *tag, const char *new_soname,
                            bool refuse_unloadable, char *out, size_t outsz, int *fd_out, uvg_elf_info *info,
                            char *why, size_t whylen)
{
    unsigned char *buf = NULL;
    char detail[256] = "";
    int fd = -1, ofd = -1, rc;
    struct stat st;
    uint64_t size, strtab_va = 0, strsz = 0, soname_off = 0, strtab_fo = 0;
    bool have_strtab = false, have_strsz = false;
    const Elf64_Ehdr *eh;
    const Elf64_Phdr *ph;
    const Elf64_Dyn *dyn = NULL;
    size_t dync = 0, ndyn = 0;

    memset(info, 0, sizeof(*info));
    *fd_out = -1;
    if (outsz) {
        out[0] = '\0';
    }
    /* src_fd: the exact image an earlier load kept (read from offset 0, the descriptor stays the caller's) */
    fd = src_fd >= 0 ? fcntl(src_fd, F_DUPFD_CLOEXEC, 0) : open(src, O_RDONLY | O_CLOEXEC);
    if (fd < 0 || fstat(fd, &st) != 0) {
        rc = -errno;
        snprintf(why, whylen, "cannot open %s%s: %s", src, src_fd >= 0 ? " (its kept image)" : "", strerror(-rc));
        goto out;
    }
    size = (uint64_t)st.st_size;
    if (!S_ISREG(st.st_mode) || size < sizeof(Elf64_Ehdr)) {
        rc = -ENOEXEC;
        snprintf(why, whylen, "%s is not an ELF64 shared object", src);
        goto out;
    }
    buf = malloc((size_t)size);
    if (!buf) {
        rc = -ENOMEM;
        snprintf(why, whylen, "no memory to read %s", src);
        goto out;
    }
    for (size_t got = 0; got < (size_t)size;) {
        ssize_t n = pread(fd, buf + got, (size_t)size - got, (off_t)got);

        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            rc = n < 0 ? -errno : -EIO;
            snprintf(why, whylen, "cannot read %s: %s", src, strerror(-rc));
            goto out;
        }
        got += (size_t)n;
    }

    /* ---- header and program headers */
    eh = (const Elf64_Ehdr *)buf;
    if (memcmp(buf, ELFMAG, SELFMAG) || buf[EI_CLASS] != ELFCLASS64) {
        rc = -ENOEXEC;
        snprintf(why, whylen, "%s is not an ELF64 shared object", src);
        goto out;
    }
    if (buf[EI_DATA] != UVG_ELF_DATA || buf[EI_VERSION] != EV_CURRENT || eh->e_version != EV_CURRENT) {
        BAD("byte order %u / version %u is not this host's", buf[EI_DATA], buf[EI_VERSION]);
    }
    if (eh->e_type != ET_DYN || eh->e_machine != UVG_ELF_MACHINE) {
        BAD("type %u machine %u, a shared object for machine %u expected", eh->e_type, eh->e_machine, UVG_ELF_MACHINE);
    }
    if (eh->e_phentsize != sizeof(Elf64_Phdr)) {
        BAD("program header entry size %u, not %zu", eh->e_phentsize, sizeof(Elf64_Phdr));
    }
    if (eh->e_phnum == 0 || eh->e_phnum == PN_XNUM || eh->e_phoff % 8 ||
        !in_file(eh->e_phoff, (uint64_t)eh->e_phnum * sizeof(Elf64_Phdr), size)) {
        BAD("program header table (offset %llu, %u entries) is not inside the file", (unsigned long long)eh->e_phoff,
            eh->e_phnum);
    }
    ph = (const Elf64_Phdr *)(buf + eh->e_phoff);
    for (unsigned i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type != PT_DYNAMIC) {
            continue;
        }
        if (++ndyn > 1) {
            BAD("more than one PT_DYNAMIC");
        }
        if (ph[i].p_offset % 8 || !in_file(ph[i].p_offset, ph[i].p_filesz, size) ||
            ph[i].p_filesz < sizeof(Elf64_Dyn) || ph[i].p_filesz % sizeof(Elf64_Dyn)) {
            BAD("PT_DYNAMIC (offset %llu, %llu bytes) is not a dynamic table inside the file",
                (unsigned long long)ph[i].p_offset, (unsigned long long)ph[i].p_filesz);
        }
        dyn = (const Elf64_Dyn *)(buf + ph[i].p_offset);
        dync = ph[i].p_filesz / sizeof(Elf64_Dyn);
    }
    if (!dyn) {
        BAD("no PT_DYNAMIC");
    }

    /* ---- dynamic table */
    {
        bool terminated = false;

        for (size_t i = 0; i < dync; i++) {
            if (dyn[i].d_tag == DT_NULL) {
                terminated = true;
                break;
            }
            switch (dyn[i].d_tag) {
            case DT_STRTAB:
                strtab_va = dyn[i].d_un.d_ptr;
                have_strtab = true;
                break;
            case DT_STRSZ:
                strsz = dyn[i].d_un.d_val;
                have_strsz = true;
                break;
            case DT_SONAME:
                soname_off = dyn[i].d_un.d_val;
                info->has_soname = true;
                break;
            case DT_FLAGS:
                info->dt_flags = dyn[i].d_un.d_val;
                break;
            case DT_FLAGS_1:
                info->dt_flags_1 = dyn[i].d_un.d_val;
                break;
            default:
                break;
            }
        }
        if (!terminated) {
            BAD("the dynamic table has no DT_NULL inside PT_DYNAMIC");
        }
    }
    if (info->has_soname) {
        bool mapped = false;

        if (!have_strtab || !have_strsz || !strsz) {
            BAD("no DT_STRTAB / DT_STRSZ");
        }
        for (unsigned i = 0; i < eh->e_phnum; i++) {
            uint64_t d;

            if (ph[i].p_type != PT_LOAD || strtab_va < ph[i].p_vaddr) {
                continue;
            }
            d = strtab_va - ph[i].p_vaddr;
            if (d <= ph[i].p_filesz && strsz <= ph[i].p_filesz - d && in_file(ph[i].p_offset, ph[i].p_filesz, size)) {
                strtab_fo = ph[i].p_offset + d;
                mapped = true;
                break;
            }
        }
        if (!mapped || !in_file(strtab_fo, strsz, size)) {
            BAD("DT_STRTAB (%llu bytes) is not inside one PT_LOAD of the file", (unsigned long long)strsz);
        }
        if (info->has_soname &&
            (soname_off >= strsz || !memchr(buf + strtab_fo + soname_off, '\0', (size_t)(strsz - soname_off)))) {
            BAD("DT_SONAME (offset %llu) is not a string inside DT_STRSZ (%llu)", (unsigned long long)soname_off,
                (unsigned long long)strsz);
        }
    }
    if (refuse_unloadable && (info->dt_flags & DF_STATIC_TLS)) {
        rc = -ENOEXEC;
        snprintf(why, whylen, "%s uses the static TLS model (DF_STATIC_TLS): it could never be unloaded "
                 "(D-RELOAD-VKCTX)", src);
        goto out;
    }
    if (refuse_unloadable && (info->dt_flags_1 & DF_1_NODELETE)) {
        rc = -ENOEXEC;
        snprintf(why, whylen, "%s is linked NODELETE: it could never be unloaded", src);
        goto out;
    }

    /* ---- the private image of exactly these bytes */
    if (new_soname && !info->has_soname) {
        rc = -ENOEXEC;
        snprintf(why, whylen, "%s has no DT_SONAME (a unique co-resident copy needs one)", src);
        goto out;
    }
    if (new_soname) {
        char *oldname = (char *)(buf + strtab_fo + soname_off);
        size_t oldlen = strlen(oldname), nl = strlen(new_soname);

        if (nl > oldlen) {
            rc = -ENAMETOOLONG;
            snprintf(why, whylen, "%s: DT_SONAME %s is shorter than the unique name %s", src, oldname, new_soname);
            goto out;
        }
        memset(oldname, 0, oldlen + 1);
        memcpy(oldname, new_soname, nl);
    }
    if ((size_t)snprintf(out, outsz, "%s.%s-XXXXXX", src, tag) >= outsz) {
        rc = -ENAMETOOLONG;
        snprintf(why, whylen, "path %s too long for a private copy", src);
        out[0] = '\0';
        goto out;
    }
    ofd = mkostemp(out, O_CLOEXEC);          /* O_CREAT | O_EXCL: a file no one else has */
    if (ofd < 0) {
        rc = -errno;
        snprintf(why, whylen, "cannot create a private copy beside %s: %s", src, strerror(-rc));
        out[0] = '\0';
        goto out;
    }
    for (size_t put = 0; put < (size_t)size;) {
        ssize_t n = write(ofd, buf + put, (size_t)size - put);

        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            rc = n < 0 ? -errno : -EIO;
            snprintf(why, whylen, "cannot write the private copy %s: %s", out, strerror(-rc));
            unlink(out);          /* our own file: O_EXCL created it */
            out[0] = '\0';
            goto out;
        }
        put += (size_t)n;
    }
    if (fchmod(ofd, 0700) != 0) {
        rc = -errno;
        snprintf(why, whylen, "cannot chmod the private copy %s: %s", out, strerror(-rc));
        unlink(out);
        out[0] = '\0';
        goto out;
    }
    *fd_out = ofd;            /* the image's identity for uvg_elf_handle_is_file after the load */
    ofd = -1;
    rc = 0;
    goto out;
malformed:
    snprintf(why, whylen, "%s: malformed ELF: %s", src, detail);
out:
    free(buf);
    if (fd >= 0) {
        close(fd);
    }
    if (ofd >= 0) {
        close(ofd);
    }
    return rc;
}
