/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Text Editor reads UTF-16, ISO-2022-JP, EUC-JP and Shift_JIS files as
 * UTF-8 text and saves them in the encoding they were read in; a text the
 * encoding cannot hold is saved as UTF-8, and a save that fails leaves the
 * file and its encoding as they were.  A file whose bytes a save would
 * write another way is told so.
 *
 *   test FOLDER	an empty folder of the test's own
 */

#include "textedit.h"
#include "base/encoding.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The bytes of the three characters meaning "Japanese" in each encoding, and in UTF-8. */
#define NIHONGO_UTF8		"\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e"
#define NIHONGO_SJIS		"\x93\xfa\x96\x7b\x8c\xea"
#define NIHONGO_EUC		"\xc6\xfc\xcb\xdc\xb8\xec"
#define NIHONGO_JIS		"\x1b$BF|K\\8l\x1b(B"

/* The half-width katakana "a i u" (U+FF71 to U+FF73): Shift_JIS bytes and their UTF-8. */
#define KANA_SJIS		"\xb1\xb2\xb3"
#define KANA_UTF8		"\xef\xbd\xb1\xef\xbd\xb2\xef\xbd\xb3"

static int failures;

static void expect(int condition, const char *what);
static void put(const char *path, const char *bytes, size_t size);
static int same(const char *path, const char *bytes, size_t size);
static int load(const char *path, struct te_buffer *buffer, struct te_file_info *info);
static int text_is(const struct te_buffer *buffer, const char *text);
static void keeps(const char *what, const char *bytes, size_t size, const char *utf8, int encoding, const char *added, const char *saved, size_t saved_size);
static void reshapes(const char *what, const char *bytes, size_t size, const char *utf8, int encoding, const char *saved, size_t saved_size);
static void check_cases(void);
static void check_reshaped(void);
static void check_refused(void);
static void check_fallback(void);

/* Runs the checks. */
int
main(
	int argc,
	char **argv)
{
	int error;

	/* The folder the test's files are in. */
	if (argc < 2)
		return 2;
	error = chdir(argv[1]);
	if (error != 0)
		return 2;

	/* Every case. */
	check_cases();
	check_reshaped();
	check_refused();
	check_fallback();

	/* The outcome. */
	if (failures != 0) {
		printf("FAIL (%d)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}

/* Counts and names a check that does not hold. */
static void
expect(
	int condition,
	const char *what)
{
	/* A check that holds says nothing. */
	if (condition)
		return;

	/* One that does not is named. */
	printf("FAIL %s\n", what);
	failures++;
}

/* Writes a file of the given bytes. */
static void
put(
	const char *path,
	const char *bytes,
	size_t size)
{
	FILE *file;

	/* All of them, or the test cannot go on. */
	file = fopen(path, "wb");
	if (file == NULL)
		exit(2);
	if (size != 0 && fwrite(bytes, 1, size, file) != size)
		exit(2);
	fclose(file);
}

/* Tells whether a file holds exactly the given bytes. */
static int
same(
	const char *path,
	const char *bytes,
	size_t size)
{
	char read_bytes[512];
	size_t length;
	FILE *file;

	/* A file that is not there holds nothing. */
	file = fopen(path, "rb");
	if (file == NULL)
		return 0;

	/* Its whole content, compared. */
	length = fread(read_bytes, 1, sizeof(read_bytes), file);
	fclose(file);
	if (length != size)
		return 0;
	if (memcmp(read_bytes, bytes, size) != 0)
		return 0;

	/* The same. */
	return 1;
}

/* Reads a file the editor's way into a buffer; returns what te_file_read returned. */
static int
load(
	const char *path,
	struct te_buffer *buffer,
	struct te_file_info *info)
{
	char *text;
	size_t length;
	int error;

	/* The file. */
	error = te_file_read(path, &text, &length, info);
	if (error != 0)
		return error;

	/* Its text as the document's. */
	error = te_buffer_init(buffer, text, length);
	free(text);
	return error;
}

/* Tells whether a buffer holds exactly a text. */
static int
text_is(
	const struct te_buffer *buffer,
	const char *text)
{
	const char *first;
	const char *second;
	size_t first_length;
	size_t second_length;
	size_t length;

	/* The two runs, against the text in two parts. */
	te_buffer_segments(buffer, &first, &first_length, &second, &second_length);
	length = strlen(text);
	if (length != first_length + second_length)
		return 0;
	if (first_length != 0 && memcmp(text, first, first_length) != 0)
		return 0;
	if (second_length != 0 && memcmp(text + first_length, second, second_length) != 0)
		return 0;

	/* The same. */
	return 1;
}

/*
 * One file: read, compared, saved as it was (the same bytes), then a text
 * added at its end and saved (the bytes given).
 */
static void
keeps(
	const char *what,
	const char *bytes,
	size_t size,
	const char *utf8,
	int encoding,
	const char *added,
	const char *saved,
	size_t saved_size)
{
	struct te_buffer buffer;
	struct te_file_info info;
	char name[256];
	int error;

	/* The file, read. */
	put("f.txt", bytes, size);
	error = load("f.txt", &buffer, &info);
	snprintf(name, sizeof(name), "%s: read", what);
	expect(error == 0, name);
	if (error != 0)
		return;
	snprintf(name, sizeof(name), "%s: encoding %d (%s)", what, info.encoding, te_encoding_name(info.encoding));
	expect(info.encoding == encoding, name);
	snprintf(name, sizeof(name), "%s: text", what);
	expect(text_is(&buffer, utf8), name);
	snprintf(name, sizeof(name), "%s: no bytes change form", what);
	expect(info.reshaped == 0, name);

	/* Saved untouched, it is the same bytes. */
	error = te_file_write("f.txt", &buffer, &info);
	snprintf(name, sizeof(name), "%s: saved as it was", what);
	expect(error == 0 && same("f.txt", bytes, size), name);

	/* With more text, in the same encoding. */
	error = te_buffer_insert(&buffer, te_buffer_length(&buffer), added, strlen(added));
	if (error == 0)
		error = te_file_write("f.txt", &buffer, &info);
	snprintf(name, sizeof(name), "%s: saved with more", what);
	expect(error == 0 && info.encoding == encoding && same("f.txt", saved, saved_size), name);
	te_buffer_free(&buffer);
}

/* Each encoding's files. */
static void
check_cases(void)
{
	/* UTF-8 as before. */
	keeps("utf-8", NIHONGO_UTF8 "\n", 10, NIHONGO_UTF8 "\n", 0,
	      "a", NIHONGO_UTF8 "\na", 11);

	/* Shift_JIS, then a line in it. */
	keeps("shift_jis", NIHONGO_SJIS "\n", 7, NIHONGO_UTF8 "\n", WB_ENCODING_SHIFT_JIS,
	      NIHONGO_UTF8 "\n", NIHONGO_SJIS "\n" NIHONGO_SJIS "\n", 14);

	/* Shift_JIS of CR LF lines. */
	keeps("shift_jis crlf", NIHONGO_SJIS "\r\n" NIHONGO_SJIS "\r\n", 16,
	      NIHONGO_UTF8 "\n" NIHONGO_UTF8 "\n", WB_ENCODING_SHIFT_JIS,
	      "a\n", NIHONGO_SJIS "\r\n" NIHONGO_SJIS "\r\na\r\n", 19);

	/* EUC-JP. */
	keeps("euc-jp", NIHONGO_EUC "\n", 7, NIHONGO_UTF8 "\n", WB_ENCODING_EUC_JP,
	      NIHONGO_UTF8, NIHONGO_EUC "\n" NIHONGO_EUC, 13);

	/* ISO-2022-JP, all ASCII bytes. */
	keeps("iso-2022-jp", NIHONGO_JIS "\n", 13, NIHONGO_UTF8 "\n", WB_ENCODING_ISO_2022_JP,
	      "a", NIHONGO_JIS "\na", 14);

	/* UTF-16 little endian with its mark. */
	keeps("utf-16le", "\xff\xfe\xe5\x65\x2c\x67\x9e\x8a", 8, NIHONGO_UTF8, WB_ENCODING_UTF_16LE,
	      "a", "\xff\xfe\xe5\x65\x2c\x67\x9e\x8a" "a\0", 10);

	/* UTF-16 big endian with its mark. */
	keeps("utf-16be", "\xfe\xff\x65\xe5\x67\x2c\x8a\x9e", 8, NIHONGO_UTF8, WB_ENCODING_UTF_16BE,
	      "a", "\xfe\xff\x65\xe5\x67\x2c\x8a\x9e\0a", 10);

	/* Half-width katakana: EUC-JP cannot read the last byte. */
	keeps("half-width", KANA_SJIS, 3, KANA_UTF8, WB_ENCODING_SHIFT_JIS,
	      "a", KANA_SJIS "a", 4);
}

/*
 * One file whose bytes a save writes another way: read, told so, saved (the
 * bytes given, the same characters).
 */
static void
reshapes(
	const char *what,
	const char *bytes,
	size_t size,
	const char *utf8,
	int encoding,
	const char *saved,
	size_t saved_size)
{
	struct te_buffer buffer;
	struct te_file_info info;
	char name[256];
	int error;

	/* The file, read and told. */
	put("r.txt", bytes, size);
	error = load("r.txt", &buffer, &info);
	snprintf(name, sizeof(name), "%s: read", what);
	expect(error == 0, name);
	if (error != 0)
		return;
	snprintf(name, sizeof(name), "%s: encoding %d (%s)", what, info.encoding, te_encoding_name(info.encoding));
	expect(info.encoding == encoding, name);
	snprintf(name, sizeof(name), "%s: text", what);
	expect(text_is(&buffer, utf8), name);
	snprintf(name, sizeof(name), "%s: told", what);
	expect(info.reshaped == 1, name);

	/* Saved, the characters are written the encoding's way. */
	error = te_file_write("r.txt", &buffer, &info);
	snprintf(name, sizeof(name), "%s: saved", what);
	expect(error == 0 && info.encoding == encoding && same("r.txt", saved, saved_size), name);
	te_buffer_free(&buffer);
}

/* Duplicate codes, an older escape, and a choice settled by writing back. */
static void
check_reshaped(void)
{
	struct te_buffer buffer;
	struct te_file_info info;
	const char *first;
	const char *second;
	size_t first_length;
	size_t second_length;
	int error;

	/* U+2252 as NEC row 13 has it (87 90), which a save writes as 81 e0. */
	reshapes("nec duplicate", NIHONGO_SJIS "\x87\x90\n", 9, NIHONGO_UTF8 "\xe2\x89\x92\n", WB_ENCODING_SHIFT_JIS,
		 NIHONGO_SJIS "\x81\xe0\n", 9);

	/* ISO-2022-JP with the escape of JIS X 0208-1978, which a save writes as 1983's. */
	reshapes("jis 1978", "\x1b$@F|K\\8l\x1b(B\n", 13, NIHONGO_UTF8 "\n", WB_ENCODING_ISO_2022_JP,
		 NIHONGO_JIS "\n", 13);

	/*
	 * EUC-JP bytes (a half-width katakana, then a kanji of JIS) that also
	 * read as Shift_JIS, with no half-width katakana but with a code a save
	 * would write elsewhere: the reading that writes them back is taken.
	 */
	put("r.txt", "\x8e\xb1\xed\xa1\n", 5);
	error = load("r.txt", &buffer, &info);
	expect(error == 0 && info.encoding == WB_ENCODING_EUC_JP && info.reshaped == 0, "settled by writing back: EUC-JP");
	if (error != 0)
		return;
	te_buffer_segments(&buffer, &first, &first_length, &second, &second_length);
	expect(first_length >= 3U && memcmp(first, "\xef\xbd\xb1", 3) == 0, "settled by writing back: its katakana");
	error = te_file_write("r.txt", &buffer, &info);
	expect(error == 0 && same("r.txt", "\x8e\xb1\xed\xa1\n", 5), "settled by writing back: saved as it was");
	te_buffer_free(&buffer);
}

/* Files that are not plain text, and bytes of no encoding. */
static void
check_refused(void)
{
	struct te_buffer buffer;
	struct te_file_info info;
	int error;

	/* A NUL without a UTF-16 mark. */
	put("n.txt", "a\0b", 3);
	error = load("n.txt", &buffer, &info);
	expect(error == EILSEQ, "nul: EILSEQ");

	/* A U+0000 in a UTF-16 file. */
	put("n.txt", "\xff\xfe\0\0", 4);
	error = load("n.txt", &buffer, &info);
	expect(error == EILSEQ, "utf-16 nul: EILSEQ");

	/* A UTF-16 file cut in the middle of a unit. */
	put("n.txt", "\xff\xfe" "a", 3);
	error = load("n.txt", &buffer, &info);
	expect(error == EILSEQ, "utf-16 cut: EILSEQ");

	/* Bytes no encoding reads stay as they are. */
	put("n.txt", "a\xff\xff" "b", 4);
	error = load("n.txt", &buffer, &info);
	expect(error == 0 && info.encoding == 0 && info.invalid == 1, "unknown bytes: kept");
	if (error == 0) {
		error = te_file_write("n.txt", &buffer, &info);
		expect(error == 0 && same("n.txt", "a\xff\xff" "b", 4), "unknown bytes: saved as they were");
		te_buffer_free(&buffer);
	}

	/* A UTF-8 mark means UTF-8, whatever else is in it. */
	put("n.txt", "\xef\xbb\xbf" "a" NIHONGO_SJIS, 10);
	error = load("n.txt", &buffer, &info);
	expect(error == 0 && info.encoding == 0 && info.bom == 1, "utf-8 mark: UTF-8");
	if (error == 0)
		te_buffer_free(&buffer);

	/* An escape inside UTF-8 with non-ASCII letters is not ISO-2022-JP. */
	put("n.txt", NIHONGO_UTF8 "\x1b$B", 12);
	error = load("n.txt", &buffer, &info);
	expect(error == 0 && info.encoding == 0, "utf-8 with an escape: UTF-8");
	if (error == 0)
		te_buffer_free(&buffer);
}

/* A character the encoding lacks, and a save that fails. */
static void
check_fallback(void)
{
	struct te_buffer buffer;
	struct te_file_info info;
	int error;

	/* Shift_JIS with an emoji (U+1F600) is saved as UTF-8, whole. */
	put("e.txt", NIHONGO_SJIS, 6);
	error = load("e.txt", &buffer, &info);
	expect(error == 0 && info.encoding == WB_ENCODING_SHIFT_JIS, "emoji: read");
	if (error != 0)
		return;
	error = te_buffer_insert(&buffer, te_buffer_length(&buffer), "\xf0\x9f\x98\x80", 4);
	if (error == 0)
		error = te_file_write("e.txt", &buffer, &info);
	expect(error == 0 && info.encoding == 0, "emoji: saved as UTF-8");
	expect(same("e.txt", NIHONGO_UTF8 "\xf0\x9f\x98\x80", 13), "emoji: the whole text in UTF-8");
	te_buffer_free(&buffer);

	/* A yen sign (U+00A5) would come back from Shift_JIS as a backslash. */
	put("e.txt", NIHONGO_SJIS, 6);
	error = load("e.txt", &buffer, &info);
	if (error != 0)
		return;
	error = te_buffer_insert(&buffer, 0, "\xc2\xa5", 2);
	if (error == 0)
		error = te_file_write("e.txt", &buffer, &info);
	expect(error == 0 && info.encoding == 0 && same("e.txt", "\xc2\xa5" NIHONGO_UTF8, 11), "yen: saved as UTF-8");
	te_buffer_free(&buffer);

	/* A save that fails keeps the encoding and the file. */
	error = mkdir("ro", 0755);
	expect(error == 0, "read-only: folder");
	put("ro/e.txt", NIHONGO_SJIS, 6);
	error = load("ro/e.txt", &buffer, &info);
	if (error != 0)
		return;
	expect(chmod("ro", 0555) == 0, "read-only: made");
	error = te_buffer_insert(&buffer, 0, "\xf0\x9f\x98\x80", 4);
	if (error == 0)
		error = te_file_write("ro/e.txt", &buffer, &info);
	expect(error == EACCES || error == EPERM || geteuid() == 0, "read-only: refused");
	if (error != 0)
		expect(info.encoding == WB_ENCODING_SHIFT_JIS && same("ro/e.txt", NIHONGO_SJIS, 6), "read-only: as it was");
	(void)chmod("ro", 0755);
	te_buffer_free(&buffer);
}
