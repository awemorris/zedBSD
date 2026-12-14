/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Monetary formatting (POSIX.1-2024 XBD <monetary.h>).
 */

#ifndef LIBC_MONETARY_H
#define LIBC_MONETARY_H

#ifdef __cplusplus
extern "C" {
#endif

#include <locale.h>
#include <sys/types.h>

ssize_t strfmon(char *, size_t, const char *, ...);
ssize_t strfmon_l(char *, size_t, locale_t, const char *, ...);

#ifdef __cplusplus
}
#endif

#endif
