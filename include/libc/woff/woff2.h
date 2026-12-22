/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * libwoff: zedBSD's own reader of WOFF 2.0 web font files.  One call turns
 * a WOFF 2.0 file into the sfnt (TrueType) file it carries, which a program
 * opens as it opens a .ttf file.  The compressed stream is read with
 * <brotli/decode.h>.
 */

#ifndef WOFF_WOFF2_H
#define WOFF_WOFF2_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Decodes a WOFF 2.0 file into the sfnt (TrueType) file it carries; for a
 * collection, the font face (0 the first) as a font of its own.  limit is the
 * most bytes the decompressed data and the sfnt may each take.  On success
 * *sfnt is memory from malloc() holding *sfnt_length bytes and one zero byte
 * after them, which the caller frees with free().  Returns 0, EINVAL (a
 * damaged file, one over limit, face out of range), ENOTSUP (CFF outlines or
 * a collection) or ENOMEM; on an error nothing is left allocated.
 */
int woff2_decode(const unsigned char *bytes, size_t length, unsigned face, size_t limit, unsigned char **sfnt, size_t *sfnt_length);

#ifdef __cplusplus
}
#endif

#endif
