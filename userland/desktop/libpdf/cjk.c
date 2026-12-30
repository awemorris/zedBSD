/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The national codings in which an old PDF's Chinese, Japanese and Korean
 * fonts write their characters (ISO 32000-1 table 118): Shift_JIS, EUC-JP,
 * JIS X 0208's two-byte codes, GBK, Big5 and Korea's Unified Hangul Code.
 *
 * The bytes are read as the WHATWG Encoding Standard's decoders read them
 * (libbrowser's base/encoding.c does the same from the same indexes), one
 * character at a time.  Bytes that stand for nothing give 0, and take as
 * many bytes as the code would have had, so that what follows is not
 * shifted; a four-byte GB 18030 character and a JIS X 0212 one are read
 * past.  The indexes are cjk-table.inc (tools/gen-cjk.py).
 */

#include <stddef.h>
#include <stdint.h>

#include <pdf.h>

#include "internal.h"

#include "cjk-table.inc"

/* The number of entries of an index. */
#define CJK_COUNT(table) (sizeof(table) / sizeof((table)[0]))

/* The Shift_JIS pointers of the user-defined area, which are private use characters. */
#define CJK_SJIS_PRIVATE_FIRST 8836U
#define CJK_SJIS_PRIVATE_LAST 10715U

static uint32_t cjk_lookup(const uint16_t *index, size_t count, size_t pointer);
static uint32_t cjk_big5_lookup(size_t pointer);
static void cjk_shift_jis(const unsigned char *bytes, size_t length, size_t *used, uint32_t *character);
static void cjk_euc_jp(const unsigned char *bytes, size_t length, size_t *used, uint32_t *character);
static void cjk_jis(const unsigned char *bytes, size_t length, size_t *used, uint32_t *character);
static void cjk_gbk_decode(const unsigned char *bytes, size_t length, size_t *used, uint32_t *character);
static void cjk_big5_decode(const unsigned char *bytes, size_t length, size_t *used, uint32_t *character);
static void cjk_uhc_decode(const unsigned char *bytes, size_t length, size_t *used, uint32_t *character);

/*
 * Reads one character of a national coding: *used is the bytes it took (1 to
 * 4, never more than length), *character what it stands for, 0 for bytes
 * that stand for nothing.  length is at least one.
 */
void
pdf_cjk_decode(
	enum pdf_cjk_coding coding,
	const unsigned char *bytes,
	size_t length,
	size_t *used,
	uint32_t *character)
{
	/* Nothing is known until a decoder says so. */
	*used = 1;
	*character = 0;

	/* JIS has no single bytes. */
	if (coding == PDF_CJK_JIS) {
		cjk_jis(bytes, length, used, character);
		return;
	}

	/* ASCII is itself in every other coding. */
	if (bytes[0] < 0x80) {
		*character = bytes[0];
		return;
	}

	/* The coding's own bytes. */
	switch (coding) {
	case PDF_CJK_SHIFT_JIS:
		cjk_shift_jis(bytes, length, used, character);
		break;
	case PDF_CJK_EUC_JP:
		cjk_euc_jp(bytes, length, used, character);
		break;
	case PDF_CJK_GBK:
		cjk_gbk_decode(bytes, length, used, character);
		break;
	case PDF_CJK_BIG5:
		cjk_big5_decode(bytes, length, used, character);
		break;
	case PDF_CJK_UHC:
		cjk_uhc_decode(bytes, length, used, character);
		break;
	default:
		break;
	}
}

/* The code point of a pointer of an index, or 0. */
static uint32_t
cjk_lookup(
	const uint16_t *index,
	size_t count,
	size_t pointer)
{
	/* Past the index there is none. */
	if (pointer >= count)
		return 0;

	/* Succeeded: the entry, 0 for none. */
	return index[pointer];
}

/* The code point of a Big5 pointer, of plane 0 or 2, or 0. */
static uint32_t
cjk_big5_lookup(
	size_t pointer)
{
	uint32_t character;
	size_t low;
	size_t high;
	size_t middle;

	/* Plane 0 is in the index. */
	character = cjk_lookup(cjk_big5, CJK_COUNT(cjk_big5), pointer);
	if (character != 0)
		return character;

	/* Plane 2 is in the sorted list of pointers. */
	low = 0;
	high = CJK_COUNT(cjk_big5_high);
	while (low < high) {
		middle = low + (high - low) / 2;
		if (cjk_big5_high[middle][0] == pointer)
			return 0x20000U + cjk_big5_high[middle][1];
		if (cjk_big5_high[middle][0] < pointer) {
			low = middle + 1;
		} else {
			high = middle;
		}
	}

	/* The pointer has none. */
	return 0;
}

/* Reads a Shift_JIS character: the half-width katakana, or a pair of the JIS X 0208 index. */
static void
cjk_shift_jis(
	const unsigned char *bytes,
	size_t length,
	size_t *used,
	uint32_t *character)
{
	unsigned lead;
	unsigned trail;
	unsigned lead_offset;
	unsigned offset;
	size_t pointer;

	/* 0x80 and the half-width katakana are single bytes. */
	lead = bytes[0];
	if (lead == 0x80) {
		*character = lead;
		return;
	}
	if (lead >= 0xA1 && lead <= 0xDF) {
		*character = 0xFF61U - 0xA1U + lead;
		return;
	}

	/* Anything but a lead byte, or a lead byte alone, stands for nothing. */
	if (lead > 0xFC || lead == 0xA0 || length < 2)
		return;
	*used = 2;

	/* The second byte, in the ranges of one. */
	trail = bytes[1];
	if (trail < 0x40 || trail == 0x7F || trail > 0xFC)
		return;
	offset = 0x41U;
	if (trail < 0x7F)
		offset = 0x40U;
	lead_offset = 0xC1U;
	if (lead < 0xA0)
		lead_offset = 0x81U;
	pointer = (size_t)(lead - lead_offset) * 188U + trail - offset;

	/* The user-defined area, else the index. */
	if (pointer >= CJK_SJIS_PRIVATE_FIRST && pointer <= CJK_SJIS_PRIVATE_LAST) {
		*character = 0xE000U + (uint32_t)(pointer - CJK_SJIS_PRIVATE_FIRST);
		return;
	}
	*character = cjk_lookup(cjk_jis0208, CJK_COUNT(cjk_jis0208), pointer);
}

/* Reads an EUC-JP character: a half-width katakana after 0x8E, a JIS X 0212 one after 0x8F (read past), or a JIS X 0208 pair. */
static void
cjk_euc_jp(
	const unsigned char *bytes,
	size_t length,
	size_t *used,
	uint32_t *character)
{
	unsigned lead;
	unsigned trail;
	size_t pointer;

	/* JIS X 0212 takes three bytes, and this reader has none of its characters. */
	lead = bytes[0];
	if (lead == 0x8F) {
		*used = 3;
		if (length < 3)
			*used = length;
		return;
	}

	/* Anything but a lead byte, or a lead byte alone, stands for nothing. */
	if ((lead != 0x8E && (lead < 0xA1 || lead > 0xFE)) || length < 2)
		return;
	*used = 2;
	trail = bytes[1];

	/* The half-width katakana. */
	if (lead == 0x8E) {
		if (trail >= 0xA1 && trail <= 0xDF)
			*character = 0xFF61U - 0xA1U + trail;
		return;
	}

	/* The first 94 rows of JIS X 0208. */
	if (trail < 0xA1 || trail > 0xFE)
		return;
	pointer = (size_t)(lead - 0xA1U) * 94U + (trail - 0xA1U);
	*character = cjk_lookup(cjk_jis0208, CJK_COUNT(cjk_jis0208), pointer);
}

/* Reads a two-byte JIS X 0208 code (both bytes 0x21 to 0x7E). */
static void
cjk_jis(
	const unsigned char *bytes,
	size_t length,
	size_t *used,
	uint32_t *character)
{
	size_t pointer;

	/* A last lone byte is nothing. */
	if (length < 2)
		return;
	*used = 2;
	if (bytes[0] < 0x21 || bytes[0] > 0x7E || bytes[1] < 0x21 || bytes[1] > 0x7E)
		return;

	/* Succeeded: the row and the cell of the index. */
	pointer = (size_t)(bytes[0] - 0x21U) * 94U + (bytes[1] - 0x21U);
	*character = cjk_lookup(cjk_jis0208, CJK_COUNT(cjk_jis0208), pointer);
}

/* Reads a GBK character: the euro sign, a pair of GB 18030's index, or one of its four-byte forms (read past). */
static void
cjk_gbk_decode(
	const unsigned char *bytes,
	size_t length,
	size_t *used,
	uint32_t *character)
{
	unsigned lead;
	unsigned trail;
	unsigned offset;
	size_t pointer;

	/* 0x80 is the euro sign; 0xFF and a lone lead byte stand for nothing. */
	lead = bytes[0];
	if (lead == 0x80) {
		*character = 0x20ACU;
		return;
	}
	if (lead > 0xFE || length < 2)
		return;
	*used = 2;
	trail = bytes[1];

	/* A digit second, then a byte like a lead and another digit, is a four-byte form. */
	if (trail >= 0x30 && trail <= 0x39) {
		if (length >= 4 &&
		    bytes[2] >= 0x81 && bytes[2] <= 0xFE &&
		    bytes[3] >= 0x30 && bytes[3] <= 0x39)
			*used = 4;
		return;
	}

	/* A pair of the index. */
	if (trail < 0x40 || trail == 0x7F || trail > 0xFE)
		return;
	offset = 0x41U;
	if (trail < 0x7F)
		offset = 0x40U;
	pointer = (size_t)(lead - 0x81U) * 190U + trail - offset;
	*character = cjk_lookup(cjk_gbk, CJK_COUNT(cjk_gbk), pointer);
}

/* Reads a Big5 character (with Hong Kong's additions; the four pairs that are two characters stand for nothing). */
static void
cjk_big5_decode(
	const unsigned char *bytes,
	size_t length,
	size_t *used,
	uint32_t *character)
{
	unsigned lead;
	unsigned trail;
	unsigned offset;
	size_t pointer;

	/* Anything but a lead byte, or a lead byte alone, stands for nothing. */
	lead = bytes[0];
	if (lead == 0x80 || lead > 0xFE || length < 2)
		return;
	*used = 2;

	/* The second byte, in the ranges of one. */
	trail = bytes[1];
	if (trail < 0x40 || (trail > 0x7E && trail < 0xA1) || trail > 0xFE)
		return;
	offset = 0x62U;
	if (trail < 0x7F)
		offset = 0x40U;
	pointer = (size_t)(lead - 0x81U) * 157U + trail - offset;
	*character = cjk_big5_lookup(pointer);
}

/* Reads a character of Korea's Unified Hangul Code. */
static void
cjk_uhc_decode(
	const unsigned char *bytes,
	size_t length,
	size_t *used,
	uint32_t *character)
{
	unsigned lead;
	unsigned trail;
	size_t pointer;

	/* Anything but a lead byte, or a lead byte alone, stands for nothing. */
	lead = bytes[0];
	if (lead == 0x80 || lead > 0xFE || length < 2)
		return;
	*used = 2;

	/* The second byte, in the ranges of one. */
	trail = bytes[1];
	if (trail < 0x41 || trail > 0xFE)
		return;
	pointer = (size_t)(lead - 0x81U) * 190U + (trail - 0x41U);
	*character = cjk_lookup(cjk_uhc, CJK_COUNT(cjk_uhc), pointer);
}
