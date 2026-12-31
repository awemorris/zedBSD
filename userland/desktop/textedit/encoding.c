/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text encodings Text Editor reads besides UTF-8: UTF-16 with a byte
 * order mark, and the Japanese ISO-2022-JP, EUC-JP and Shift_JIS, told
 * apart by their bytes.  The text is edited as UTF-8 and saved in the
 * encoding it was read in.  A Japanese encoding writes some characters in
 * one way where a file may hold another (a duplicate code, another escape),
 * so a reading is checked by writing it back.
 *
 * The conversions are the web browser engine's (libbrowser/base/encoding,
 * the WHATWG Encoding Standard), whose tables come with their own notice
 * (libbrowser/base/encoding-table.c).
 */

#include "textedit.h"

#include "base/base.h"
#include "base/encoding.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The escape sequences that switch ISO-2022-JP to a Japanese set, three bytes each. */
#define ENCODING_ESCAPE_JIS_1978	"\033$@"
#define ENCODING_ESCAPE_JIS_1983	"\033$B"
#define ENCODING_ESCAPE_ROMAN		"\033(J"
#define ENCODING_ESCAPE_LENGTH		3U

/* What writing a reading back in its encoding gives: the file's bytes, other bytes of the same characters, or no bytes at all. */
#define ENCODING_SAME		0
#define ENCODING_RESHAPED	1
#define ENCODING_UNWRITABLE	2

static int encoding_decode(int encoding, const unsigned char *bytes, size_t length, struct wb_units *units, unsigned long *errors);
static int encoding_japanese(const unsigned char *bytes, size_t length, struct wb_units *units, int *encoding, int *form);
static int encoding_written(int encoding, const struct wb_units *units, const unsigned char *bytes, size_t length, int *form);
static int encoding_escaped(const unsigned char *bytes, size_t length);
static size_t encoding_halfwidth(const struct wb_units *units);
static int encoding_replace(const struct wb_units *units, char **text, size_t *length);
static int encoding_utf16(int encoding, const struct wb_units *units, unsigned char **bytes, size_t *size);
static int encoding_legacy(int encoding, const struct wb_units *units, unsigned char **bytes, size_t *size);

/*
 * Tells the encoding of a file's bytes (in allocated memory) and, when it
 * is not UTF-8, puts the text in UTF-8 in its place.  *encoding is the one
 * it was read in (0: UTF-8, or bytes of no encoding the editor tells,
 * which are kept as they are).  *reshaped is 1 when a save would write
 * the same characters with some other bytes.
 *
 * Returns 0, ENOMEM, or EILSEQ for a file that is not plain text (a NUL
 * without a UTF-16 mark, a broken UTF-16 unit, or a U+0000 in it).
 */
int
te_encoding_read(
	char **text,
	size_t *length,
	int *encoding,
	int *reshaped)
{
	struct wb_units units;
	const unsigned char *bytes;
	const void *nul;
	unsigned long errors;
	size_t skip;
	int mark;
	int found;
	int escaped;
	int valid;
	int form;
	int error;

	/* UTF-8 until the bytes say otherwise. */
	*encoding = WB_ENCODING_UTF_8;
	*reshaped = 0;
	bytes = (const unsigned char *)*text;
	wb_units_init(&units);

	/* A UTF-16 byte order mark says the encoding; the mark is not part of the text. */
	mark = wb_encoding_bom(bytes, *length, &skip);
	if (mark == WB_ENCODING_UTF_16LE || mark == WB_ENCODING_UTF_16BE) {
		errors = 0;
		error = encoding_decode(mark, bytes + skip, *length - skip, &units, &errors);

		/* A broken unit would be lost by a save, so the file is not taken as a text. */
		if (error == 0 && errors != 0)
			error = EILSEQ;

		/* The text in UTF-8 in the bytes' place. */
		if (error == 0)
			error = encoding_replace(&units, text, length);
		wb_units_release(&units);
		if (error != 0)
			return error;

		/* Succeeded: a UTF-16 text. */
		*encoding = mark;
		return 0;
	}

	/* Without such a mark a NUL byte says it is not plain text. */
	nul = memchr(bytes, '\0', *length);
	if (nul != NULL)
		return EILSEQ;

	/* A UTF-8 byte order mark says UTF-8, whatever else the bytes hold. */
	if (mark == WB_ENCODING_UTF_8)
		return 0;

	/* ISO-2022-JP is all ASCII bytes, so its escapes are looked for before UTF-8 is. */
	found = WB_ENCODING_UTF_8;
	form = ENCODING_SAME;
	error = 0;
	escaped = encoding_escaped(bytes, *length);
	if (escaped) {
		errors = 0;
		error = encoding_decode(WB_ENCODING_ISO_2022_JP, bytes, *length, &units, &errors);
		if (error == 0 && errors == 0)
			found = WB_ENCODING_ISO_2022_JP;
		if (found == WB_ENCODING_ISO_2022_JP)
			error = encoding_written(found, &units, bytes, *length, &form);
	}

	/* Bytes that are not UTF-8 may be one of the Japanese encodings. */
	valid = te_file_valid_utf8(*text, *length);
	if (error == 0 && found == WB_ENCODING_UTF_8 && !valid)
		error = encoding_japanese(bytes, *length, &units, &found, &form);

	/* The text in UTF-8 in the bytes' place, when they were of another encoding. */
	if (error == 0 && found != WB_ENCODING_UTF_8)
		error = encoding_replace(&units, text, length);
	wb_units_release(&units);
	if (error != 0)
		return error;

	/* Succeeded: the encoding is told; one that cannot be written at all is told at the save. */
	*encoding = found;
	*reshaped = form == ENCODING_RESHAPED;
	return 0;
}

/*
 * Makes the bytes of a text (UTF-8) in an encoding other than UTF-8 that
 * te_encoding_read told, in allocated memory (the caller frees it).
 *
 * Returns 0, ENOMEM, or EILSEQ when the encoding cannot hold the text
 * whole (a character it has not, or bytes that are not UTF-8).
 */
int
te_encoding_write(
	int encoding,
	const char *text,
	size_t length,
	unsigned char **bytes,
	size_t *size)
{
	struct wb_units units;
	int valid;
	int error;

	/* Nothing made yet. */
	*bytes = NULL;
	*size = 0;

	/* Bytes that are not UTF-8 would turn into U+FFFD: they are not converted. */
	valid = te_file_valid_utf8(text, length);
	if (!valid)
		return EILSEQ;

	/* The text's characters. */
	wb_units_init(&units);
	error = wb_utf8_to_units((const unsigned char *)text, length, &units);

	/* In the encoding's bytes. */
	if (error == 0) {
		if (encoding == WB_ENCODING_UTF_16LE || encoding == WB_ENCODING_UTF_16BE) {
			error = encoding_utf16(encoding, &units, bytes, size);
		} else {
			error = encoding_legacy(encoding, &units, bytes, size);
		}
	}

	/* The characters go; a failure is reported. */
	wb_units_release(&units);
	if (error != 0)
		return error;

	/* Succeeded: the bytes are the caller's. */
	return 0;
}

/*
 * Reports the name of an encoding te_encoding_read told ("Shift_JIS",
 * "UTF-8" for 0).
 */
const char *
te_encoding_name(
	int encoding)
{
	const char *name;

	/* The standard's name. */
	name = wb_encoding_name(encoding);

	/* Reports the name. */
	return name;
}

/* Decodes a whole text of an encoding into units (cleared first), counting its errors; returns 0 or an errno value. */
static int
encoding_decode(
	int encoding,
	const unsigned char *bytes,
	size_t length,
	struct wb_units *units,
	unsigned long *errors)
{
	struct wb_decoder decoder;
	int error;

	/* A fresh decoder over the whole stream. */
	wb_units_clear(units);
	wb_decoder_init(&decoder, encoding);
	error = wb_decoder_feed(&decoder, bytes, length, 1, units);
	if (error != 0)
		return error;

	/* Succeeded: the text, and how many of its sequences were errors. */
	*errors = decoder.errors;
	return 0;
}

/*
 * Decodes bytes that are not UTF-8 as EUC-JP and as Shift_JIS and keeps the
 * one without errors; when both have none, the one with fewer half-width
 * katakana (the one the other's bytes would turn into), EUC-JP when they
 * are as many.  A choice that would not write the file's bytes back gives
 * way to the other reading when that one would.  *form says what writing
 * the choice back gives.  Leaves *encoding alone when neither reads.
 * Returns 0 or an errno value.
 */
static int
encoding_japanese(
	const unsigned char *bytes,
	size_t length,
	struct wb_units *units,
	int *encoding,
	int *form)
{
	struct wb_units euc;
	struct wb_units sjis;
	const struct wb_units *chosen;
	const struct wb_units *other;
	unsigned long euc_errors;
	unsigned long sjis_errors;
	size_t euc_halfwidth;
	size_t sjis_halfwidth;
	int found;
	int other_found;
	int other_form;
	int error;

	/* Both readings of the bytes. */
	wb_units_init(&euc);
	wb_units_init(&sjis);
	euc_errors = 0;
	sjis_errors = 0;
	error = encoding_decode(WB_ENCODING_EUC_JP, bytes, length, &euc, &euc_errors);
	if (error == 0)
		error = encoding_decode(WB_ENCODING_SHIFT_JIS, bytes, length, &sjis, &sjis_errors);

	/* EUC-JP when it reads the bytes. */
	chosen = NULL;
	found = WB_ENCODING_UTF_8;
	if (error == 0 && euc_errors == 0) {
		chosen = &euc;
		found = WB_ENCODING_EUC_JP;
	}

	/* Shift_JIS when only it reads them, or reads them with fewer half-width katakana. */
	if (error == 0 && sjis_errors == 0) {
		euc_halfwidth = encoding_halfwidth(&euc);
		sjis_halfwidth = encoding_halfwidth(&sjis);
		if (chosen == NULL || sjis_halfwidth < euc_halfwidth) {
			chosen = &sjis;
			found = WB_ENCODING_SHIFT_JIS;
		}
	}

	/* Whether the choice writes the file's bytes back. */
	*form = ENCODING_SAME;
	if (chosen != NULL)
		error = encoding_written(found, chosen, bytes, length, form);

	/* The other reading, when it has no errors, is the one when only it writes them back. */
	other = NULL;
	other_found = WB_ENCODING_UTF_8;
	if (chosen == &euc && sjis_errors == 0) {
		other = &sjis;
		other_found = WB_ENCODING_SHIFT_JIS;
	} else if (chosen == &sjis && euc_errors == 0) {
		other = &euc;
		other_found = WB_ENCODING_EUC_JP;
	}
	if (error == 0 && *form != ENCODING_SAME && other != NULL) {
		other_form = ENCODING_UNWRITABLE;
		error = encoding_written(other_found, other, bytes, length, &other_form);
		if (error == 0 && other_form == ENCODING_SAME) {
			chosen = other;
			found = other_found;
			*form = ENCODING_SAME;
		}
	}

	/* The chosen reading for the caller. */
	if (error == 0 && chosen != NULL) {
		wb_units_clear(units);
		error = wb_units_append(units, chosen->data, chosen->length);
		if (error == 0)
			*encoding = found;
	}

	/* Both readings go; a failure is reported. */
	wb_units_release(&euc);
	wb_units_release(&sjis);
	if (error != 0)
		return error;

	/* Succeeded: told, or neither. */
	return 0;
}

/*
 * Writes a reading back in its encoding as a save would and compares it
 * with the file's bytes; *form is ENCODING_SAME, ENCODING_RESHAPED or
 * ENCODING_UNWRITABLE.  Returns 0 or an errno value.
 */
static int
encoding_written(
	int encoding,
	const struct wb_units *units,
	const unsigned char *bytes,
	size_t length,
	int *form)
{
	unsigned char *made;
	size_t size;
	int differs;
	int error;

	/* The bytes a save would make; a character the encoding lacks makes none. */
	made = NULL;
	size = 0;
	error = encoding_legacy(encoding, units, &made, &size);
	if (error == EILSEQ) {
		*form = ENCODING_UNWRITABLE;
		return 0;
	}
	if (error != 0)
		return error;

	/* The same as the file's, or not. */
	*form = ENCODING_SAME;
	differs = 0;
	if (size != length)
		differs = 1;
	else if (length != 0U)
		differs = memcmp(made, bytes, length);
	if (differs != 0)
		*form = ENCODING_RESHAPED;
	free(made);

	/* Succeeded: compared. */
	return 0;
}

/* Tells whether the bytes switch ISO-2022-JP to a Japanese set anywhere. */
static int
encoding_escaped(
	const unsigned char *bytes,
	size_t length)
{
	size_t index;
	int first;
	int second;
	int roman;

	/* Each place an escape's three bytes fit. */
	for (index = 0; index + ENCODING_ESCAPE_LENGTH <= length; index++) {
		if (bytes[index] != 0x1bU)
			continue;
		first = memcmp(bytes + index, ENCODING_ESCAPE_JIS_1978, ENCODING_ESCAPE_LENGTH);
		second = memcmp(bytes + index, ENCODING_ESCAPE_JIS_1983, ENCODING_ESCAPE_LENGTH);
		roman = memcmp(bytes + index, ENCODING_ESCAPE_ROMAN, ENCODING_ESCAPE_LENGTH);
		if (first == 0 || second == 0 || roman == 0)
			return 1;
	}

	/* No such escape. */
	return 0;
}

/* Counts the half-width katakana (U+FF61 to U+FF9F) of a text. */
static size_t
encoding_halfwidth(
	const struct wb_units *units)
{
	size_t index;
	size_t count;

	/* Each unit in that range. */
	count = 0;
	for (index = 0; index < units->length; index++) {
		if (units->data[index] >= 0xff61U && units->data[index] <= 0xff9fU)
			count++;
	}

	/* Reports how many. */
	return count;
}

/* Puts the UTF-8 of a decoded text in place of the file's bytes; returns 0, ENOMEM or EILSEQ (a U+0000 in it). */
static int
encoding_replace(
	const struct wb_units *units,
	char **text,
	size_t *length)
{
	struct wb_buffer buffer;
	char *copy;
	size_t index;
	int error;

	/* A NUL character is not plain text. */
	for (index = 0; index < units->length; index++) {
		if (units->data[index] == 0U)
			return EILSEQ;
	}

	/* The text in UTF-8. */
	wb_buffer_init(&buffer);
	error = wb_units_to_utf8(units->data, units->length, &buffer);
	if (error != 0) {
		wb_buffer_release(&buffer);
		return error;
	}

	/* In memory of the caller's kind (at least a byte, so that NULL means failure). */
	copy = malloc(buffer.length + 1U);
	if (copy == NULL) {
		wb_buffer_release(&buffer);
		return ENOMEM;
	}

	/* The bytes, then the old memory goes. */
	if (buffer.length != 0U)
		memcpy(copy, buffer.data, buffer.length);
	free(*text);
	*text = copy;
	*length = buffer.length;
	wb_buffer_release(&buffer);

	/* Succeeded: the text is UTF-8. */
	return 0;
}

/* Makes UTF-16 bytes with their byte order mark; returns 0 or ENOMEM. */
static int
encoding_utf16(
	int encoding,
	const struct wb_units *units,
	unsigned char **bytes,
	size_t *size)
{
	unsigned char *out;
	unsigned unit;
	size_t index;
	size_t at;
	int big;

	/* The mark and two bytes a unit. */
	out = malloc(2U + units->length * 2U);
	if (out == NULL)
		return ENOMEM;

	/* Which byte of a unit comes first. */
	big = 0;
	if (encoding == WB_ENCODING_UTF_16BE)
		big = 1;

	/* The mark (U+FEFF), then each unit, in that order. */
	at = 0;
	for (index = 0; index <= units->length; index++) {
		unit = 0xfeffU;
		if (index != 0U)
			unit = units->data[index - 1U];
		if (big) {
			out[at] = (unsigned char)(unit >> 8);
			out[at + 1U] = (unsigned char)(unit & 0xffU);
		} else {
			out[at] = (unsigned char)(unit & 0xffU);
			out[at + 1U] = (unsigned char)(unit >> 8);
		}

		/* The next unit's place. */
		at += 2U;
	}

	/* Succeeded: the bytes. */
	*bytes = out;
	*size = at;
	return 0;
}

/*
 * Makes the bytes of a Japanese encoding, checked by reading them back: a
 * character the encoding lacks (written by the encoder as "&#N;") or one
 * that does not come back as itself gives EILSEQ.  Returns 0 or an errno
 * value.
 */
static int
encoding_legacy(
	int encoding,
	const struct wb_units *units,
	unsigned char **bytes,
	size_t *size)
{
	struct wb_buffer buffer;
	struct wb_units back;
	unsigned char *out;
	unsigned long errors;
	int differs;
	int error;

	/* The bytes in the encoding. */
	wb_buffer_init(&buffer);
	wb_units_init(&back);
	error = wb_encoding_encode(encoding, units->data, units->length, &buffer);

	/* Read back the same way. */
	errors = 0;
	if (error == 0)
		error = encoding_decode(encoding, buffer.data, buffer.length, &back, &errors);

	/* They must give the very same characters. */
	if (error == 0) {
		differs = 0;
		if (errors != 0 || back.length != units->length)
			differs = 1;
		else if (units->length != 0U)
			differs = memcmp(back.data, units->data, units->length * sizeof(units->data[0]));
		if (differs != 0)
			error = EILSEQ;
	}

	/* A copy for the caller (at least a byte, so that NULL means failure). */
	out = NULL;
	if (error == 0) {
		out = malloc(buffer.length + 1U);
		if (out == NULL)
			error = ENOMEM;
	}
	if (error == 0 && buffer.length != 0U)
		memcpy(out, buffer.data, buffer.length);
	if (error == 0) {
		*bytes = out;
		*size = buffer.length;
	}

	/* The working text goes; a failure is reported. */
	wb_units_release(&back);
	wb_buffer_release(&buffer);
	if (error != 0)
		return error;

	/* Succeeded: the bytes are the caller's. */
	return 0;
}
