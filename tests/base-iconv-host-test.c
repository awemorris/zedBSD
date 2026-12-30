/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the C library's character set conversion, called directly.
 *
 * Each case gives the bytes of one call, the room for the output, and what
 * the call must return, write and leave unread.  The expected bytes follow
 * from the encoding forms themselves, not from any other converter.
 */

#include <ctype.h>
#include <errno.h>
#include <iconv.h>
#include <stdio.h>
#include <string.h>

/* A byte string literal and the number of bytes in it. */
#define BYTES(literal)	(literal), (sizeof(literal) - 1)

/* Room in the output for a case that is not about running out of it. */
#define PLENTY		1024U

/* How many cases failed, reported when every case has run. */
static int failures;

static void check_names(void);
static void check_latin1(void);
static void check_utf16_forms(void);
static void check_byte_order_mark(void);
static void check_surrogates(void);
static void check_small_output(void);
static void check_state(void);
static void check_refusals(void);
static void check_name(const char *name, int known);
static void check_open(const char *to, const char *from, int known);
static iconv_t open_or_fail(const char *to, const char *from);
static void check_call(const char *name, iconv_t conversion, const char *input, size_t input_size, size_t room, int wanted_error, size_t wanted_result, const char *wanted, size_t wanted_size, size_t wanted_left);
static void check_once(const char *name, const char *to, const char *from, const char *input, size_t input_size, int wanted_error, size_t wanted_result, const char *wanted, size_t wanted_size, size_t wanted_left);
static void fail(const char *name, const char *what);

/*
 * Runs every case and reports how many failed.
 */
int
main(void)
{
	/* Runs the cases, one group for each thing the conversion must do. */
	check_names();
	check_latin1();
	check_utf16_forms();
	check_byte_order_mark();
	check_surrogates();
	check_small_output();
	check_state();
	check_refusals();

	/* Tells how many cases failed. */
	if (failures != 0) {
		printf("%d case(s) failed\n", failures);
		return 1;
	}

	/* Succeeded: every case passed. */
	return 0;
}

/* Checks which names open a conversion, in either case of letters. */
static void
check_names(void)
{
	static const char *const known[] = {
		"", "UTF-8", "UTF8",
		"ASCII", "US-ASCII", "ANSI_X3.4-1968", "646",
		"ISO-8859-1", "ISO8859-1", "ISO_8859-1", "ISO_8859-1:1987",
		"ISO-IR-100", "LATIN1", "L1", "IBM819", "CP819", "CSISOLATIN1",
		"UTF-16", "UTF16", "CSUTF16",
		"UTF-16BE", "UTF16BE", "CSUTF16BE",
		"UTF-16LE", "UTF16LE", "CSUTF16LE",
	};
	static const char *const unknown[] = {
		"WINDOWS-1252", "UTF-32", "UCS-2", "UTF-16X",
	};
	size_t i;

	/* Opens each name this library converts. */
	for (i = 0; i < sizeof(known) / sizeof(known[0]); i++)
		check_name(known[i], 1);

	/* Refuses each name it does not. */
	for (i = 0; i < sizeof(unknown) / sizeof(unknown[0]); i++)
		check_name(unknown[i], 0);
}

/* Checks ISO-8859-1, whose byte values are the character numbers. */
static void
check_latin1(void)
{
	char every_byte[256];
	size_t i;

	/* Reads bytes of both halves, the C1 controls among them. */
	check_once("A2 latin1 to utf-8", "UTF-8", "LATIN1",
		   BYTES("\x63\x61\x66\xE9\x80\xFF"), 0, 0,
		   BYTES("\x63\x61\x66\xC3\xA9\xC2\x80\xC3\xBF"), 0);

	/* Writes them back to one byte each. */
	check_once("A3 utf-8 to latin1", "LATIN1", "UTF-8",
		   BYTES("\x63\x61\x66\xC3\xA9\xC2\x80\xC3\xBF"), 0, 0,
		   BYTES("\x63\x61\x66\xE9\x80\xFF"), 0);

	/* A character above U+00FF cannot be written. */
	check_once("A4 latin1 refuses", "LATIN1", "UTF-8",
		   BYTES("\x61\xE3\x81\x82\x62"), EILSEQ, 0,
		   BYTES("\x61"), 4);
	check_once("A5 latin1 translit", "LATIN1//TRANSLIT", "UTF-8",
		   BYTES("\x61\xE3\x81\x82\x62"), 0, 1,
		   BYTES("\x61\x3F\x62"), 0);
	check_once("A5 latin1 ignore", "LATIN1//IGNORE", "UTF-8",
		   BYTES("\x61\xE3\x81\x82\x62"), 0, 1,
		   BYTES("\x61\x62"), 0);

	/* Every byte value goes through unchanged. */
	for (i = 0; i < sizeof(every_byte); i++)
		every_byte[i] = (char)i;
	check_once("A6 every latin1 byte", "LATIN1", "LATIN1",
		   every_byte, sizeof(every_byte), 0, 0,
		   every_byte, sizeof(every_byte), 0);
}

/* Checks the three UTF-16 names in both directions. */
static void
check_utf16_forms(void)
{
	/* The text: 'a', e with acute, hiragana A and U+1F600. */
	check_once("A7 to utf-16be", "UTF-16BE", "UTF-8",
		   BYTES("\x61\xC3\xA9\xE3\x81\x82\xF0\x9F\x98\x80"), 0, 0,
		   BYTES("\x00\x61\x00\xE9\x30\x42\xD8\x3D\xDE\x00"), 0);
	check_once("A8 to utf-16le", "UTF-16LE", "UTF-8",
		   BYTES("\x61\xC3\xA9\xE3\x81\x82\xF0\x9F\x98\x80"), 0, 0,
		   BYTES("\x61\x00\xE9\x00\x42\x30\x3D\xD8\x00\xDE"), 0);
	check_once("A8 to utf-16", "UTF-16", "UTF-8",
		   BYTES("\x61\xC3\xA9\xE3\x81\x82\xF0\x9F\x98\x80"), 0, 0,
		   BYTES("\xFE\xFF\x00\x61\x00\xE9\x30\x42\xD8\x3D\xDE\x00"), 0);

	/* Reads each of them back under the same name. */
	check_once("A9 from utf-16be", "UTF-8", "UTF-16BE",
		   BYTES("\x00\x61\x00\xE9\x30\x42\xD8\x3D\xDE\x00"), 0, 0,
		   BYTES("\x61\xC3\xA9\xE3\x81\x82\xF0\x9F\x98\x80"), 0);
	check_once("A9 from utf-16le", "UTF-8", "UTF-16LE",
		   BYTES("\x61\x00\xE9\x00\x42\x30\x3D\xD8\x00\xDE"), 0, 0,
		   BYTES("\x61\xC3\xA9\xE3\x81\x82\xF0\x9F\x98\x80"), 0);
	check_once("A9 from utf-16", "UTF-8", "UTF-16",
		   BYTES("\xFE\xFF\x00\x61\x00\xE9\x30\x42\xD8\x3D\xDE\x00"), 0, 0,
		   BYTES("\x61\xC3\xA9\xE3\x81\x82\xF0\x9F\x98\x80"), 0);
}

/* Checks how a byte order mark is read. */
static void
check_byte_order_mark(void)
{
	iconv_t conversion;

	/* The mark tells the order, and without one the order is big-endian. */
	check_once("A10 mark ff fe", "UTF-8", "UTF-16",
		   BYTES("\xFF\xFE\x61\x00"), 0, 0, BYTES("\x61"), 0);
	check_once("A10 mark fe ff", "UTF-8", "UTF-16",
		   BYTES("\xFE\xFF\x00\x61"), 0, 0, BYTES("\x61"), 0);
	check_once("A10 no mark", "UTF-8", "UTF-16",
		   BYTES("\x00\x61"), 0, 0, BYTES("\x61"), 0);

	/* With the order named, the mark is an ordinary character. */
	check_once("A11 utf-16be keeps the mark", "UTF-8", "UTF-16BE",
		   BYTES("\xFE\xFF\x00\x61"), 0, 0, BYTES("\xEF\xBB\xBF\x61"), 0);
	check_once("A11 utf-16le keeps the mark", "UTF-8", "UTF-16LE",
		   BYTES("\xFF\xFE\x61\x00"), 0, 0, BYTES("\xEF\xBB\xBF\x61"), 0);

	/* Only the first mark is taken as one. */
	check_once("A12 second mark", "UTF-8", "UTF-16",
		   BYTES("\xFF\xFE\x61\x00\xFF\xFE"), 0, 0,
		   BYTES("\x61\xEF\xBB\xBF"), 0);

	/* The input arrives one byte at a time. */
	conversion = open_or_fail("UTF-8", "UTF-16");
	check_call("A13 half a mark", conversion, BYTES("\xFF"), PLENTY,
		   EINVAL, 0, BYTES(""), 1);
	check_call("A13 a whole mark", conversion, BYTES("\xFF\xFE"), PLENTY,
		   0, 0, BYTES(""), 0);
	check_call("A13 one byte", conversion, BYTES("\x3D"), PLENTY,
		   EINVAL, 0, BYTES(""), 1);
	check_call("A13 high half", conversion, BYTES("\x3D\xD8"), PLENTY,
		   EINVAL, 0, BYTES(""), 2);
	check_call("A13 high half and a byte", conversion, BYTES("\x3D\xD8\x00"), PLENTY,
		   EINVAL, 0, BYTES(""), 3);
	check_call("A13 both halves", conversion, BYTES("\x3D\xD8\x00\xDE"), PLENTY,
		   0, 0, BYTES("\xF0\x9F\x98\x80"), 0);
	(void)iconv_close(conversion);
}

/* Checks surrogate halves that are wrong, cut short, or at the limits. */
static void
check_surrogates(void)
{
	/* A low half with no high half before it. */
	check_once("A14 lone low half", "UTF-8", "UTF-16BE",
		   BYTES("\x00\x61\xDC\x00\x00\x62"), EILSEQ, 0,
		   BYTES("\x61"), 4);
	check_once("A14 lone low half ignored", "UTF-8//IGNORE", "UTF-16BE",
		   BYTES("\x00\x61\xDC\x00\x00\x62"), 0, 1,
		   BYTES("\x61\x62"), 0);

	/* A high half followed by something else. */
	check_once("A15 lone high half", "UTF-8", "UTF-16BE",
		   BYTES("\xD8\x00\x00\x62"), EILSEQ, 0, BYTES(""), 4);
	check_once("A15 lone high half ignored", "UTF-8//IGNORE", "UTF-16BE",
		   BYTES("\xD8\x00\x00\x62"), 0, 1, BYTES("\x62"), 0);

	/* A pair cut short waits, even with //IGNORE. */
	check_once("A16 cut pair", "UTF-8//IGNORE", "UTF-16BE",
		   BYTES("\x00\x61\xD8\x3D"), EINVAL, 0, BYTES("\x61"), 2);

	/* The lowest and the highest pair, and the highest single unit. */
	check_once("A17 lowest pair", "UTF-8", "UTF-16BE",
		   BYTES("\xD8\x00\xDC\x00"), 0, 0, BYTES("\xF0\x90\x80\x80"), 0);
	check_once("A17 highest pair", "UTF-8", "UTF-16BE",
		   BYTES("\xDB\xFF\xDF\xFF"), 0, 0, BYTES("\xF4\x8F\xBF\xBF"), 0);
	check_once("A17 highest unit", "UTF-8", "UTF-16BE",
		   BYTES("\xFF\xFF"), 0, 0, BYTES("\xEF\xBF\xBF"), 0);
}

/* Checks output that runs out around a byte order mark or a pair. */
static void
check_small_output(void)
{
	iconv_t conversion;

	/* Too small for the mark: nothing moves. */
	conversion = open_or_fail("UTF-16", "UTF-8");
	check_call("A18 no room", conversion, BYTES("\x61"), 0,
		   E2BIG, 0, BYTES(""), 1);
	check_call("A18 one byte of room", conversion, BYTES("\x61"), 1,
		   E2BIG, 0, BYTES(""), 1);

	/* Room for the mark only, and the mark is not written twice. */
	check_call("A19 room for the mark", conversion, BYTES("\x61"), 2,
		   E2BIG, 0, BYTES("\xFE\xFF"), 1);
	check_call("A20 after the mark", conversion, BYTES("\x61"), 2,
		   0, 0, BYTES("\x00\x61"), 0);
	(void)iconv_close(conversion);

	/* One byte more than the mark takes. */
	conversion = open_or_fail("UTF-16", "UTF-8");
	check_call("A19 room for the mark and a byte", conversion, BYTES("\x61"), 3,
		   E2BIG, 0, BYTES("\xFE\xFF"), 1);
	(void)iconv_close(conversion);

	/* A pair is written whole or not at all. */
	conversion = open_or_fail("UTF-16LE", "UTF-8");
	check_call("A21 half a pair of room", conversion, BYTES("\xF0\x9F\x98\x80"), 3,
		   E2BIG, 0, BYTES(""), 4);
	check_call("A21 room for the pair", conversion, BYTES("\xF0\x9F\x98\x80"), 4,
		   0, 0, BYTES("\x3D\xD8\x00\xDE"), 0);
	(void)iconv_close(conversion);
}

/* Checks what a descriptor keeps between calls. */
static void
check_state(void)
{
	iconv_t conversion;
	size_t result;

	/* No mark is written before there is a character. */
	conversion = open_or_fail("UTF-16", "UTF-8");
	check_call("A22 empty input", conversion, BYTES(""), PLENTY,
		   0, 0, BYTES(""), 0);
	check_call("A22 first character", conversion, BYTES("\x61"), PLENTY,
		   0, 0, BYTES("\xFE\xFF\x00\x61"), 0);
	(void)iconv_close(conversion);

	/* A call without input brings back the state of a new descriptor. */
	conversion = open_or_fail("UTF-16", "UTF-16");
	check_call("A23 little-endian text", conversion, BYTES("\xFF\xFE\x61\x00"), PLENTY,
		   0, 0, BYTES("\xFE\xFF\x00\x61"), 0);
	result = iconv(conversion, NULL, NULL, NULL, NULL);
	if (result != 0)
		fail("A23 reset", "it did not return 0");
	check_call("A23 big-endian text after the reset", conversion, BYTES("\xFE\xFF\x00\x62"), PLENTY,
		   0, 0, BYTES("\xFE\xFF\x00\x62"), 0);
	(void)iconv_close(conversion);

	/* A byte that is not ASCII stays refused. */
	check_once("A24 not ascii", "UTF-16BE", "ASCII",
		   BYTES("\x61\x80"), EILSEQ, 0, BYTES("\x00\x61"), 1);
}

/* Checks a descriptor that iconv_open() did not return. */
static void
check_refusals(void)
{
	iconv_t volatile never_opened;
	size_t result;
	int closed;

	/* Converts with no descriptor. */
	errno = 0;
	result = iconv((iconv_t)NULL, NULL, NULL, NULL, NULL);
	if (result != (size_t)-1)
		fail("A25 convert", "it did not fail");
	else if (errno != EBADF)
		fail("A25 convert", "errno is not EBADF");

	/* Closes what was never opened; volatile hides the value from the compiler. */
	never_opened = (iconv_t)-1;
	errno = 0;
	closed = iconv_close(never_opened);
	if (closed != -1)
		fail("A25 close", "it did not fail");
	else if (errno != EBADF)
		fail("A25 close", "errno is not EBADF");
}

/* Opens one name in both directions, in small and in capital letters. */
static void
check_name(
	const char *name,
	int known)
{
	char lower[64];
	char upper[64];
	size_t length;
	size_t i;

	/* Spells the name both ways, the terminator included. */
	length = strlen(name);
	for (i = 0; i <= length; i++) {
		lower[i] = (char)tolower((unsigned char)name[i]);
		upper[i] = (char)toupper((unsigned char)name[i]);
	}

	/* The name is looked up the same as source and as target. */
	check_open("UTF-8", lower, known);
	check_open(lower, "UTF-8", known);
	check_open("UTF-8", upper, known);
	check_open(upper, "UTF-8", known);
}

/* Checks that one pair of names opens, or is refused with EINVAL. */
static void
check_open(
	const char *to,
	const char *from,
	int known)
{
	char name[160];
	iconv_t conversion;

	/* Names the case by the pair. */
	(void)snprintf(name, sizeof(name), "A1 from '%s' to '%s'", from, to);

	/* Opens the conversion. */
	errno = 0;
	conversion = iconv_open(to, from);

	/* A known pair opens; any other is an invalid argument. */
	if (known) {
		if (conversion == (iconv_t)-1)
			fail(name, "it did not open");
		else
			(void)iconv_close(conversion);
	} else {
		if (conversion != (iconv_t)-1) {
			fail(name, "it opened");
			(void)iconv_close(conversion);
		} else if (errno != EINVAL) {
			fail(name, "errno is not EINVAL");
		}
	}
}

/* Opens a conversion a case needs; a refusal is counted as a failure. */
static iconv_t
open_or_fail(
	const char *to,
	const char *from)
{
	iconv_t conversion;

	/* Opens the conversion; the calls that follow then fail with EBADF. */
	conversion = iconv_open(to, from);
	if (conversion == (iconv_t)-1)
		fail(to, "the conversion did not open");

	/* Succeeded or not: the caller converts with what there is. */
	return conversion;
}

/* Makes one call of iconv() and compares everything it did. */
static void
check_call(
	const char *name,
	iconv_t conversion,
	const char *input,
	size_t input_size,
	size_t room,
	int wanted_error,
	size_t wanted_result,
	const char *wanted,
	size_t wanted_size,
	size_t wanted_left)
{
	char source[PLENTY];
	char target[PLENTY];
	char *in;
	char *out;
	size_t in_left;
	size_t out_left;
	size_t result;
	size_t made;
	size_t taken;
	int difference;
	int error;

	/* Lays out the input, which iconv() takes through a plain pointer. */
	memcpy(source, input, input_size);
	in = source;
	in_left = input_size;
	out = target;
	out_left = room;

	/* Converts, keeping the error before anything can change it. */
	errno = 0;
	result = iconv(conversion, &in, &in_left, &out, &out_left);
	error = errno;

	/* Compares the return value and the error. */
	if (wanted_error == 0) {
		if (result != wanted_result) {
			fail(name, "wrong return value");
			return;
		}
	} else {
		if (result != (size_t)-1) {
			fail(name, "it did not fail");
			return;
		}
		if (error != wanted_error) {
			fail(name, "wrong errno");
			return;
		}
	}

	/* Compares how much was written and the room left. */
	made = (size_t)(out - target);
	if (made != wanted_size) {
		fail(name, "wrong output length");
		return;
	}
	if (out_left != room - wanted_size) {
		fail(name, "wrong room left");
		return;
	}

	/* Compares the bytes written. */
	difference = memcmp(target, wanted, wanted_size);
	if (difference != 0) {
		fail(name, "wrong output bytes");
		return;
	}

	/* Compares how much of the input was taken. */
	taken = (size_t)(in - source);
	if (in_left != wanted_left) {
		fail(name, "wrong input left");
		return;
	}
	if (taken != input_size - wanted_left)
		fail(name, "the input pointer is wrong");
}

/* Opens a new conversion, makes one call with plenty of room and closes it. */
static void
check_once(
	const char *name,
	const char *to,
	const char *from,
	const char *input,
	size_t input_size,
	int wanted_error,
	size_t wanted_result,
	const char *wanted,
	size_t wanted_size,
	size_t wanted_left)
{
	iconv_t conversion;

	/* Opens the conversion for this case alone. */
	conversion = open_or_fail(to, from);
	if (conversion == (iconv_t)-1)
		return;

	/* Converts and compares. */
	check_call(name, conversion, input, input_size, PLENTY, wanted_error,
		   wanted_result, wanted, wanted_size, wanted_left);
	(void)iconv_close(conversion);
}

/* Reports one failed case. */
static void
fail(
	const char *name,
	const char *what)
{
	/* Prints one line and counts the case. */
	printf("FAIL %s: %s\n", name, what);
	failures++;
}
