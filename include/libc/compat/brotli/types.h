/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * libbrotli-compat: zedBSD's own implementation of the decoding part of
 * the Brotli library's interface.  It holds no code of the Brotli library;
 * the names and types are those of its public <brotli/types.h>, declared
 * here anew.  Programs of the packages use the real library
 * (/usr/include/brotli/types.h); base programs include
 * <compat/brotli/types.h> (usually through <compat/brotli/decode.h>).
 */

#ifndef KERN_COMPAT_BROTLI_TYPES_H
#define KERN_COMPAT_BROTLI_TYPES_H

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

#ifdef __cplusplus
}
#endif

#endif
