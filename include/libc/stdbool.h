/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef LIBC_STDBOOL_H
#define LIBC_STDBOOL_H

/*
 * C23 makes bool, true and false keywords, so the header keeps only the
 * obsolescent __bool_true_false_are_defined (ISO C23 7.19).  The earlier
 * revisions get the three macros.
 */
#if !defined(__cplusplus) && defined(__STDC_VERSION__) && __STDC_VERSION__ >= 202311L
#define __bool_true_false_are_defined 1
#else
#define bool _Bool
#define true 1
#define false 0
#define __bool_true_false_are_defined 1
#endif

#endif
