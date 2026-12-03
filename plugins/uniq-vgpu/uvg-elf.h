/*
 * uvg-elf.h - checked ELF64 shared-object reader and private unique-SONAME copy, shared by the frozen shim (core
 * copies) and the core (libmlapi copies).  UD-1 H-A W6, audit ruling 20261203T104337Z blocker 4.
 *
 * The object is read whole and checked before anything is written or loaded: ELF64, the host byte order and machine,
 * ET_DYN, a program-header table of native Elf64_Phdr entries inside the file, exactly one PT_DYNAMIC inside the file
 * and terminated by DT_NULL, and (when a SONAME is read or replaced) DT_STRTAB/DT_STRSZ mapped by one PT_LOAD inside the
 * file with DT_SONAME a NUL-terminated string inside DT_STRSZ.  A copy is written to a PRIVATE file created with
 * O_EXCL beside the source (mkostemp: "<src>.<tag>-XXXXXX"), so $ORIGIN still resolves the object's sibling
 * dependencies and no other process's (or earlier load's) file is ever truncated, overwritten or unlinked; the caller
 * dlopen()s it and unlinks it.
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

/* Check src.  new_soname == NULL: check only.  Otherwise write a private copy whose DT_SONAME is new_soname (no longer
 * than the original) to "<src>.<tag>-XXXXXX" and return its path in out.  0, or -errno with the reason in why
 * ("<src>: malformed ELF: ..." for a header the checks refuse). */
int uvg_elf_private_copy(const char *src, const char *tag, const char *new_soname, char *out, size_t outsz,
                         uvg_elf_info *info, char *why, size_t whylen);

#endif /* UVG_ELF_H */
