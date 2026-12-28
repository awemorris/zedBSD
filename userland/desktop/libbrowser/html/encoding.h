/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The encoding a page's bytes are read in.
 *
 * It is the HTML Standard's "determining the character encoding": the byte
 * order mark, the Content-Type's charset, the prescan of a byte stream (the
 * start of the document is read for a meta element that names the
 * encoding), the parent document's encoding and a guess from the bytes.  A
 * text and an XML document read the same marks and charset, but not a meta.
 */

#ifndef KEILAND_BROWSER_HTML_ENCODING_H
#define KEILAND_BROWSER_HTML_ENCODING_H

#include <stddef.h>

#include "base/encoding.h"

/* The most bytes at the start of a document that the prescan reads. */
#define HTML_ENCODING_PRESCAN_MAX	1024U

/* How far the meta of the head is looked for past the prescan. */
#define HTML_ENCODING_HEAD_MAX		65536U

/* How many bytes the guess from the bytes reads. */
#define HTML_ENCODING_DETECT_MAX	65536U

/* The encoding of a document that declares none and whose bytes are all ASCII: the default of the locale (Japanese). */
#define HTML_ENCODING_DEFAULT		WB_ENCODING_SHIFT_JIS

/*
 * Reads the encoding a meta element names in the first 1024 bytes.
 *
 * Returns an encoding (enum wb_encoding in base/encoding.h; UTF-16 is
 * UTF-8 and x-user-defined is windows-1252, as the standard says, since the
 * bytes are not what those encodings read), or WB_ENCODING_NONE when none
 * is named.
 */
int html_encoding_prescan(const unsigned char *bytes, size_t length);

/*
 * Reads the encoding a meta element names in the head, up to
 * HTML_ENCODING_HEAD_MAX bytes: what a parser that has the whole document
 * learns where the standard changes the encoding in the middle of the parse.
 * Returns an encoding as html_encoding_prescan does, or WB_ENCODING_NONE.
 */
int html_encoding_prescan_head(const unsigned char *bytes, size_t length);

/*
 * Determines the encoding of a document, as the HTML Standard's "determining
 * the character encoding" does with the whole document in hand; never
 * WB_ENCODING_NONE.
 *
 * content_type is the Content-Type header (NULL when there is none); parent
 * is the encoding of the parent document of a nested one of the same origin
 * (WB_ENCODING_NONE when there is none).  A byte order mark in the bytes
 * is returned as the encoding it names (the decoder drops the mark).
 */
int html_encoding_determine(const unsigned char *bytes, size_t length,
    const char *content_type, size_t content_type_length, int parent);

/*
 * Determines the encoding of a text that is not markup, from its byte order
 * mark, the Content-Type's charset or a guess from the bytes; never
 * WB_ENCODING_NONE.
 */
int html_encoding_determine_text(const unsigned char *bytes, size_t length,
    const char *content_type, size_t content_type_length);

/*
 * Determines the encoding of an XML document: the byte order mark, the
 * Content-Type's charset, the XML declaration's encoding, and UTF-8 when
 * none of them names one; never WB_ENCODING_NONE.
 */
int html_encoding_determine_xml(const unsigned char *bytes, size_t length,
    const char *content_type, size_t content_type_length);

#endif
