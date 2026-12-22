/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reader of WOFF 2.0 files of libwoff.
 */

#include <woff/woff2.h>

#include <errno.h>

/*
 * Decodes a WOFF 2.0 file into the sfnt file it carries.
 *
 * Nothing is read yet: every file is reported as not supported.
 */
int
woff2_decode(
	const unsigned char *bytes,
	size_t length,
	unsigned face,
	size_t limit,
	unsigned char **sfnt,
	size_t *sfnt_length)
{
	/* The arguments are not looked at until the decoder is written. */
	(void)bytes;
	(void)length;
	(void)face;
	(void)limit;
	(void)sfnt;
	(void)sfnt_length;

	/* Reports that this file cannot be read. */
	return ENOTSUP;
}
