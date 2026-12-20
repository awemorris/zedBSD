/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text encodings of the WHATWG Encoding Standard: the names a label
 * stands for, the sniffing of a byte order mark and of an XML declaration,
 * and the decoders that turn bytes of a legacy encoding into UTF-16.
 */

#ifndef KEILAND_BROWSER_BASE_ENCODING_H
#define KEILAND_BROWSER_BASE_ENCODING_H

#include <stddef.h>
#include <stdint.h>

#include "base/base.h"

/*
 * The encodings, in the order of the standard's list.
 *
 * UTF-8 is 0, so a zeroed value is the default.  The single-byte encodings
 * are the 28 from IBM866 to x-mac-cyrillic.  tools/gen-encodings.py checks
 * this order against the standard's list.
 */
enum wb_encoding {
	WB_ENCODING_UTF_8 = 0,
	WB_ENCODING_IBM866,
	WB_ENCODING_ISO_8859_2,
	WB_ENCODING_ISO_8859_3,
	WB_ENCODING_ISO_8859_4,
	WB_ENCODING_ISO_8859_5,
	WB_ENCODING_ISO_8859_6,
	WB_ENCODING_ISO_8859_7,
	WB_ENCODING_ISO_8859_8,
	WB_ENCODING_ISO_8859_8_I,
	WB_ENCODING_ISO_8859_10,
	WB_ENCODING_ISO_8859_13,
	WB_ENCODING_ISO_8859_14,
	WB_ENCODING_ISO_8859_15,
	WB_ENCODING_ISO_8859_16,
	WB_ENCODING_KOI8_R,
	WB_ENCODING_KOI8_U,
	WB_ENCODING_MACINTOSH,
	WB_ENCODING_WINDOWS_874,
	WB_ENCODING_WINDOWS_1250,
	WB_ENCODING_WINDOWS_1251,
	WB_ENCODING_WINDOWS_1252,
	WB_ENCODING_WINDOWS_1253,
	WB_ENCODING_WINDOWS_1254,
	WB_ENCODING_WINDOWS_1255,
	WB_ENCODING_WINDOWS_1256,
	WB_ENCODING_WINDOWS_1257,
	WB_ENCODING_WINDOWS_1258,
	WB_ENCODING_X_MAC_CYRILLIC,
	WB_ENCODING_GBK,
	WB_ENCODING_GB18030,
	WB_ENCODING_BIG5,
	WB_ENCODING_EUC_JP,
	WB_ENCODING_ISO_2022_JP,
	WB_ENCODING_SHIFT_JIS,
	WB_ENCODING_EUC_KR,
	WB_ENCODING_REPLACEMENT,
	WB_ENCODING_UTF_16BE,
	WB_ENCODING_UTF_16LE,
	WB_ENCODING_X_USER_DEFINED,
	WB_ENCODING_COUNT
};

#define WB_ENCODING_NONE		(-1)	/* no encoding: a label that names none, a missing declaration */
#define WB_ENCODING_SINGLE_BYTE_FIRST	WB_ENCODING_IBM866	/* the first single-byte encoding */
#define WB_ENCODING_SINGLE_BYTE_COUNT	28	/* how many single-byte encodings follow it */

/*
 * One label of the standard's list: a name an encoding goes by.
 *
 * The generated table holds them sorted in byte order, all in lower case.
 */
struct wb_encoding_label {
	const char *label;	/* the label */
	int encoding;		/* the encoding it names (enum wb_encoding) */
};

/*
 * A decoder that reads bytes of one encoding a piece at a time.
 *
 * One instance stands for one stream of bytes; it keeps what a multi-byte
 * sequence or an escape has read so far, so a stream can be fed in parts.
 * UTF-8 does not go through it (wb_utf8_to_units reads UTF-8).
 */
struct wb_decoder {
	int encoding;		/* the encoding read (enum wb_encoding) */
	int state;		/* where the encoding's state machine is */
	int output_state;	/* ISO-2022-JP: the state an escape that failed returns to */
	int output_flag;	/* ISO-2022-JP: 1 once a character was made since the last escape */
	unsigned lead;		/* the lead byte of a pair (gb18030: the first byte of a sequence), or the first byte of a UTF-16 unit */
	unsigned lead_surrogate;	/* UTF-16: a high surrogate waiting for its low one; 0 when none */
	int have_lead;		/* UTF-16: 1 when lead holds a byte (a UTF-16 byte can be 0; for the others 0 is no lead) */
	int jis0212;		/* EUC-JP: 1 when the pair being read is of the JIS X 0212 index */
	unsigned second;	/* gb18030: the second byte of a four-byte sequence; 0 when none */
	unsigned third;		/* gb18030: the third byte of one; 0 when none */
	int replaced;		/* replacement: 1 once its one error was made */
	unsigned long errors;	/* how many sequences were errors since the stream began */
};

/* The tables of the standard's lists (base/encoding-table.c). */
extern const struct wb_encoding_label wb_encoding_labels[];
extern const size_t wb_encoding_label_count;
extern const char *const wb_encoding_names[WB_ENCODING_COUNT];
extern const uint16_t wb_encoding_single_byte[WB_ENCODING_SINGLE_BYTE_COUNT][128];
extern const uint16_t wb_encoding_jis0208[];
extern const size_t wb_encoding_jis0208_count;
extern const uint16_t wb_encoding_jis0212[];
extern const size_t wb_encoding_jis0212_count;
extern const uint16_t wb_encoding_gb18030[];
extern const size_t wb_encoding_gb18030_count;
extern const uint32_t wb_encoding_gb18030_ranges[][2];
extern const size_t wb_encoding_gb18030_ranges_count;
extern const uint16_t wb_encoding_big5[];
extern const size_t wb_encoding_big5_count;
extern const unsigned char wb_encoding_big5_plane2[];
extern const uint16_t wb_encoding_euc_kr[];
extern const size_t wb_encoding_euc_kr_count;

/*
 * Returns the encoding a label names, or WB_ENCODING_NONE.
 *
 * ASCII white space around the label is dropped and ASCII letters are
 * matched in either case; a label of another character or longer than 64
 * units names nothing.
 */
int wb_encoding_from_label(const uint16_t *label, size_t length);

/* Does the same for a label held as bytes. */
int wb_encoding_from_ascii(const unsigned char *label, size_t length);

/* Returns the standard's name of an encoding ("Shift_JIS", "windows-1252"), or "UTF-8" for a value that is not one. */
const char *wb_encoding_name(int encoding);

/* Returns 1 for each encoding of the standard (this library has a decoder for every one), 0 for a value that is not one. */
int wb_encoding_decodes(int encoding);

/*
 * Reads the encoding the first charset parameter of a Content-Type names.
 *
 * Returns WB_ENCODING_NONE when type is NULL or empty, has no charset, or
 * names no encoding the standard's list holds.
 */
int wb_encoding_from_content_type(const char *type, size_t length);

/*
 * Reads a byte order mark at the start of bytes.
 *
 * Returns UTF-8 (skip 3), UTF-16BE or UTF-16LE (skip 2) and sets *skip to
 * how many bytes the mark is, or returns WB_ENCODING_NONE and sets *skip
 * to 0.
 */
int wb_encoding_bom(const unsigned char *bytes, size_t length, size_t *skip);

/*
 * Reads the encoding an XML declaration names.
 *
 * Only the first 1024 bytes are read, and only when they start with
 * "<?xml" and a space.  UTF-16 as the declared encoding is UTF-8, since
 * the bytes are not UTF-16.  Returns WB_ENCODING_NONE when there is none.
 */
int wb_encoding_xml_declared(const unsigned char *bytes, size_t length);

/* Prepares a decoder for the encoding at the start of a stream. */
void wb_decoder_init(struct wb_decoder *decoder, int encoding);

/*
 * Decodes bytes of the stream and appends the text to out.
 *
 * Each sequence that is an error gives U+FFFD and adds one to the
 * decoder's errors, so a caller can tell an error from a real U+FFFD.  When
 * last is 1 the stream ends with these bytes, so a sequence left unfinished
 * is an error too.  Returns 0, ENOMEM, or EINVAL for UTF-8 and for a
 * value that is not an encoding (nothing is read, out is not changed).
 */
int wb_decoder_feed(struct wb_decoder *decoder, const unsigned char *bytes, size_t length, int last, struct wb_units *out);

/*
 * Decodes bytes as the Encoding Standard's "decode" does.
 *
 * A byte order mark makes the encoding UTF-8, UTF-16BE or UTF-16LE whatever
 * the one asked for, and is not part of the text.  *used is the encoding
 * the bytes were read in.  Returns 0, or ENOMEM.
 */
int wb_encoding_decode(int encoding, const unsigned char *bytes, size_t length, struct wb_units *out, int *used);

/*
 * Returns the encoding the Encoding Standard's "get an output encoding"
 * gives for an encoding: replacement, UTF-16BE and UTF-16LE give UTF-8.
 */
int wb_encoding_output(int encoding);

/*
 * Encodes text in an encoding, appending the bytes to out.
 *
 * A lone surrogate is U+FFFD, and a character the encoding cannot hold is
 * written as the decimal character reference "&#N;" (the standard's "html"
 * error mode).  Returns 0, or ENOMEM.
 */
int wb_encoding_encode(int encoding, const uint16_t *units, size_t length, struct wb_buffer *out);

/*
 * Appends one name or value as application/x-www-form-urlencoded to out:
 * the text as wb_encoding_encode makes it, then its letters, digits and
 * "*-._" kept, a space as "+" and each other byte as "%" and two upper-case
 * hexadecimal digits.  Returns 0, or ENOMEM.
 */
int wb_encoding_form_urlencode(int encoding, const uint16_t *units, size_t length, struct wb_buffer *out);

#endif
