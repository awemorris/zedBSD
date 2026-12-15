/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef LIBC_STDALIGN_H
#define LIBC_STDALIGN_H

/*
 * C23 makes alignas and alignof keywords and the header provides no content
 * (ISO C23 7.15).  C11, C17 and C++ keep the macros of C17 7.15.
 */
#if defined(__cplusplus) || !defined(__STDC_VERSION__) || __STDC_VERSION__ < 202311L
#ifndef __cplusplus
#define alignas	_Alignas
#define alignof	_Alignof
#endif

#define __alignas_is_defined	1
#define __alignof_is_defined	1
#endif

#endif
