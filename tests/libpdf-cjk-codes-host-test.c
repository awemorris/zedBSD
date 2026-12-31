/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for libpdf's national codings of CJK text (cjk.c): all 65536
 * two-byte strings of each coding give the character the browser engine's
 * WHATWG decoder (libbrowser/base/encoding.c, the same indexes) gives for
 * the bytes cjk.c takes.  The differences from Python's codecs, which
 * follow other tables, are counted and printed.
 *
 *   libpdf-cjk-codes-host-test DIRECTORY
 *
 * DIRECTORY holds cp932.bin, euc_jp.bin, gbk.bin, big5hkscs.bin and
 * cp949.bin: for each two-byte string (first byte the high one) the code
 * point Python decodes it to when it is one character, else 0, as 32-bit
 * numbers.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <pdf.h>

#include "base/base.h"
#include "base/encoding.h"
#include "userland/desktop/libpdf/internal.h"

#define PAIRS 65536

static int failures;

static void
check(int passed, const char *name)
{
	if (!passed) {
		printf("FAIL %s\n", name);
		failures++;
		return;
	}
	printf("ok %s\n", name);
}

/* The one character the engine's decoder makes of the bytes, or 0 (an error, or more than one). */
static uint32_t
engine_decode(int encoding, const unsigned char *bytes, size_t length)
{
	struct wb_decoder decoder;
	struct wb_units units;
	uint32_t character;

	wb_units_init(&units);
	wb_decoder_init(&decoder, encoding);
	if (wb_decoder_feed(&decoder, bytes, length, 1, &units) != 0)
		exit(2);
	character = 0;
	if (decoder.errors == 0) {
		if (units.length == 1 && (units.data[0] < 0xd800 || units.data[0] > 0xdfff))
			character = units.data[0];
		if (units.length == 2 && units.data[0] >= 0xd800 && units.data[0] <= 0xdbff)
			character = 0x10000U + ((uint32_t)(units.data[0] - 0xd800) << 10) + (units.data[1] - 0xdc00U);
	}
	wb_units_release(&units);
	return character;
}

static void
read_python(const char *directory, const char *codec, uint32_t *table)
{
	char path[512];
	FILE *file;

	snprintf(path, sizeof(path), "%s/%s.bin", directory, codec);
	file = fopen(path, "rb");
	if (file == NULL || fread(table, sizeof(table[0]), PAIRS, file) != PAIRS) {
		fprintf(stderr, "cannot read %s\n", path);
		exit(2);
	}
	fclose(file);
}

/*
 * Compares a coding over every two-byte string with the engine's decoder
 * of the encoding, and counts the differences from Python's codec.
 */
static void
compare(enum pdf_cjk_coding coding, int encoding, const char *codec, const char *directory)
{
	static uint32_t python[PAIRS];
	unsigned char bytes[2];
	unsigned char engine_bytes[2];
	size_t used;
	uint32_t ours;
	uint32_t expected;
	unsigned pair;
	unsigned wrong;
	unsigned different;
	unsigned compared;
	char name[96];

	read_python(directory, codec, python);
	wrong = 0;
	different = 0;
	compared = 0;
	for (pair = 0; pair < PAIRS; pair++) {
		bytes[0] = (unsigned char)(pair >> 8);
		bytes[1] = (unsigned char)pair;
		ours = 0;
		pdf_cjk_decode(coding, bytes, 2, &used, &ours);
		if (used < 1 || used > 2) {
			wrong++;
			continue;
		}

		/* JIS X 0208's two-byte codes are EUC-JP's with the high bits set. */
		if (coding == PDF_CJK_JIS) {
			expected = 0;
			if (bytes[0] >= 0x21 && bytes[0] <= 0x7e && bytes[1] >= 0x21 && bytes[1] <= 0x7e) {
				engine_bytes[0] = (unsigned char)(bytes[0] | 0x80);
				engine_bytes[1] = (unsigned char)(bytes[1] | 0x80);
				expected = engine_decode(encoding, engine_bytes, 2);
			}
		} else {
			expected = engine_decode(encoding, bytes, used);
			/* JIS X 0212 is read past. */
			if (coding == PDF_CJK_EUC_JP && bytes[0] == 0x8f)
				expected = 0;
		}
		if (ours != expected) {
			if (wrong < 4)
				printf("  %s %02X%02X: %04X, engine %04X (used %zu)\n", codec, bytes[0], bytes[1], ours, expected, used);
			wrong++;
		}

		/* Python decodes a pair as a whole; a single byte first is not a pair. */
		if (coding == PDF_CJK_JIS) {
			if (bytes[0] >= 0x21 && bytes[0] <= 0x7e && bytes[1] >= 0x21 && bytes[1] <= 0x7e) {
				compared++;
				if (ours != python[pair | 0x8080U])
					different++;
			}
		} else if (used == 2) {
			compared++;
			if (ours != python[pair])
				different++;
		}
	}
	printf("%s: %u pairs compared with Python, %u differ\n", codec, compared, different);
	snprintf(name, sizeof(name), "%s: all two-byte strings decode as the engine does", codec);
	check(wrong == 0, name);
}

/* One decode, its bytes taken and its character. */
static int
decodes(enum pdf_cjk_coding coding, const char *bytes, size_t length, size_t used_expected, uint32_t character_expected)
{
	size_t used;
	uint32_t character;

	pdf_cjk_decode(coding, (const unsigned char *)bytes, length, &used, &character);
	return used == used_expected && character == character_expected;
}

int
main(int argc, char **argv)
{
	if (argc < 2) {
		fprintf(stderr, "usage: %s DIRECTORY\n", argv[0]);
		return 2;
	}
	compare(PDF_CJK_SHIFT_JIS, WB_ENCODING_SHIFT_JIS, "cp932", argv[1]);
	compare(PDF_CJK_EUC_JP, WB_ENCODING_EUC_JP, "euc_jp", argv[1]);
	compare(PDF_CJK_JIS, WB_ENCODING_EUC_JP, "euc_jp", argv[1]);
	compare(PDF_CJK_GBK, WB_ENCODING_GBK, "gbk", argv[1]);
	compare(PDF_CJK_BIG5, WB_ENCODING_BIG5, "big5hkscs", argv[1]);
	compare(PDF_CJK_UHC, WB_ENCODING_EUC_KR, "cp949", argv[1]);

	check(decodes(PDF_CJK_SHIFT_JIS, "\x93\xfa", 2, 2, 0x65e5), "Shift_JIS 93FA is U+65E5");
	check(decodes(PDF_CJK_SHIFT_JIS, "\xb1", 1, 1, 0xff71), "Shift_JIS B1 is a half-width katakana");
	check(decodes(PDF_CJK_SHIFT_JIS, "\x93", 1, 1, 0), "a lone lead byte takes one byte");
	check(decodes(PDF_CJK_EUC_JP, "\x8f\xa2\xaf", 3, 3, 0), "JIS X 0212 is read past");
	check(decodes(PDF_CJK_EUC_JP, "\x8f", 1, 1, 0), "a cut JIS X 0212 takes what there is");
	check(decodes(PDF_CJK_GBK, "\x81\x30\x81\x30", 4, 4, 0), "a four-byte GB 18030 character takes four bytes");
	check(decodes(PDF_CJK_GBK, "\x81\x30\x81", 3, 2, 0), "a cut four-byte form takes two");
	check(decodes(PDF_CJK_GBK, "\x80", 1, 1, 0x20ac), "GBK 80 is the euro sign");
	check(decodes(PDF_CJK_BIG5, "\x88\x62", 2, 2, 0), "a Big5 pair of two characters stands for nothing");
	check(decodes(PDF_CJK_JIS, "\x46", 1, 1, 0), "a lone JIS byte is nothing");

	printf("libpdf-cjk-codes-host-test: %s (%d failed)\n", failures == 0 ? "PASS" : "FAIL", failures);
	return failures == 0 ? 0 : 1;
}
