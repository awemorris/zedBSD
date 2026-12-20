/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The encoding a page's bytes declare for themselves.
 *
 * It is the HTML Standard's "prescan a byte stream to determine its
 * encoding": the start of the document is read for a meta element that
 * names the encoding.
 */

#ifndef KEILAND_BROWSER_HTML_ENCODING_H
#define KEILAND_BROWSER_HTML_ENCODING_H

#include <stddef.h>

/* The most bytes at the start of a document that the prescan reads. */
#define HTML_ENCODING_PRESCAN_MAX	1024U

/*
 * Reads the encoding a meta element names in the first 1024 bytes.
 *
 * Returns an encoding (enum wb_encoding in base/encoding.h; UTF-16 is
 * UTF-8 and x-user-defined is windows-1252, as the standard says, since the
 * bytes are not what those encodings read), or WB_ENCODING_NONE when none
 * is named.
 */
int html_encoding_prescan(const unsigned char *bytes, size_t length);

#endif
