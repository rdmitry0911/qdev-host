/*
 * uvg-elf.h - checked ELF64 shared-object reader and private unique-SONAME copy, shared by the frozen shim (core
 * copies) and the core (libmlapi copies).  UD-1 H-A W6, audit ruling 20261203T104337Z blocker 4.
 *
 * The object is read whole and checked before anything is written or loaded: ELF64, the host byte order and machine,
 * ET_DYN, a program-header table of native Elf64_Phdr entries inside the file, exactly one PT_DYNAMIC inside the file
 * and terminated by DT_NULL, and (when a SONAME is read or replaced) DT_STRTAB/DT_STRSZ mapped by one PT_LOAD inside the
 * file with DT_SONAME a NUL-terminated string inside DT_STRSZ.  The checked bytes are written to a PRIVATE file created
 * with O_EXCL beside the source (mkostemp: "<src>.<tag>-XXXXXX"), so $ORIGIN still resolves the object's sibling
 * dependencies, no other process's (or earlier load's) file is ever truncated, overwritten or unlinked, and what the
 * caller dlopen()s is the snapshot that was checked (a donor replaced meanwhile changes nothing); the caller unlinks it.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef UVG_ELF_H
#define UVG_ELF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct uvg_elf_info {
    uint64_t dt_flags;      /* DT_FLAGS (0 when absent) */
    uint64_t dt_flags_1;    /* DT_FLAGS_1 (0 when absent) */
    bool     has_soname;
} uvg_elf_info;

/* Read src ONCE, check that snapshot (and with refuse_unloadable, refuse DF_STATIC_TLS and DF_1_NODELETE on it), and
 * write exactly those bytes -- DT_SONAME replaced by new_soname (no longer than the original) or kept when NULL -- to a
 * private file "<src>.<tag>-XXXXXX" created with O_EXCL beside src.  The admission is bound to the image: the caller
 * loads the private file, never src.  0 with the path in out and an open read-only descriptor of the image in *fd_out
 * (for uvg_elf_handle_is_file after dlopen; the caller closes it and unlinks the path), or -errno with the reason in why
 * ("<src>: malformed ELF: ..." for a header the checks refuse); nothing is left on disk on failure. */
int uvg_elf_private_copy(const char *src, const char *tag, const char *new_soname, bool refuse_unloadable, char *out,
                         size_t outsz, int *fd_out, uvg_elf_info *info, char *why, size_t whylen);

/* the same, from an open descriptor of the exact image (src names it for messages and gives the copy's directory) */
int uvg_elf_private_copy_fd(int src_fd, const char *src, const char *tag, const char *new_soname,
                            bool refuse_unloadable, char *out, size_t outsz, int *fd_out, uvg_elf_info *info,
                            char *why, size_t whylen);

/* The object dlopen() returned as `handle` is mapped from the file `fd` refers to: the mapping of this process that
 * holds the object's own dynamic section (its link map's l_ld) has fd's device and inode (/proc/self/maps).  The
 * handle-to-image identity (ruling 20261203T131554Z item 4): no pathname spelling (a symlink, a later rename or a
 * replacement of the path) takes part. */
bool uvg_elf_handle_is_file(void *handle, int fd);

#endif /* UVG_ELF_H */
