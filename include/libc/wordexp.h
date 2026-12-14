/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Word expansion (POSIX.1-2024 XBD <wordexp.h>).
 */

#ifndef LIBC_WORDEXP_H
#define LIBC_WORDEXP_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>

typedef struct {
	size_t we_wordc;
	char **we_wordv;
	size_t we_offs;
} wordexp_t;

#define WRDE_APPEND	0x01
#define WRDE_DOOFFS	0x02
#define WRDE_NOCMD	0x04
#define WRDE_REUSE	0x08
#define WRDE_SHOWERR	0x10
#define WRDE_UNDEF	0x20

#define WRDE_BADCHAR	1
#define WRDE_BADVAL	2
#define WRDE_CMDSUB	3
#define WRDE_NOSPACE	4
#define WRDE_SYNTAX	5

int wordexp(const char *, wordexp_t *, int);
void wordfree(wordexp_t *);

#ifdef __cplusplus
}
#endif

#endif
