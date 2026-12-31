/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * libbrotli: zedBSD's implementation of the decoding part of
 * the Brotli library's interface.  This header holds no code of the Brotli
 * library; the names and types are those of its public <brotli/types.h>,
 * declared here anew.  Base programs include it as <brotli/types.h>
 * (usually through <brotli/decode.h>); programs of the packages use the real
 * library, whose header is installed under /usr/local/include.
 */

#ifndef KERN_BROTLI_TYPES_H
#define KERN_BROTLI_TYPES_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * The storage class of the library's calls.  The shared library exports
 * exactly the calls its version script lists, so nothing more is needed.
 */
#ifndef BROTLI_COMMON_API
#define BROTLI_COMMON_API extern
#endif

/*
 * The type of the library's boolean values: 0 is false, anything else is
 * true.
 */
typedef int BROTLI_BOOL;

#define BROTLI_TRUE 1
#define BROTLI_FALSE 0

/*
 * The functions a caller gives a decoder to get and give back its memory:
 * size bytes aligned for any object or NULL, and one that takes back what the
 * first gave (never NULL).  opaque is what the caller passed with them.
 */
typedef void *(*brotli_alloc_func)(void *opaque, size_t size);
typedef void (*brotli_free_func)(void *opaque, void *address);

#ifdef __cplusplus
}
#endif

#endif
