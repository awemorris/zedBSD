/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the mbrtowc of src/libc/locale.c on the host against a table.
 *
 * Every expected value is derived by hand from the description of mbrtowc in
 * POSIX.1-2024 and from the definition of UTF-8:
 * - The C locale has 256 characters of one byte, and the value of each is its
 *   byte.
 * - In UTF-8 a byte below 0x80 is a character by itself, 0xc2 to 0xf4 begin a
 *   longer one, 0x80 to 0xbf continue one, and anything else is an error.
 * - No byte at all, or only a part of a character, gives (size_t)-2; the part
 *   is kept in the state, and an ASCII byte after it is an error.
 * - The null character gives 0 and leaves the initial state.
 *
 * It is built by tests/libc-mbrtowc-host-test.sh, which gives the names the
 * library defines a zed_ prefix.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The library's numbers for the category and for the errors. */
#define ZED_LC_ALL 6
#define ZED_ENOENT 6

/* What mbrtowc returns for an error and for a part of a character. */
#define BAD ((size_t)-1)
#define PART ((size_t)-2)

/* The value a character has before a call that must not store one. */
#define UNTOUCHED 0x7777

/* The library's mbstate_t. */
struct zed_state {
	uint32_t value;
	uint8_t needed;
	uint8_t seen;
	uint8_t lower;
	uint8_t pad;
};

/*
 * One call: the part of a character read before it in UTF-8 (or none), the
 * locale and the bytes of the call, and what it gives.
 */
struct test_case {
	const char *name;
	const char *before;
	const char *locale;
	const char *bytes;
	size_t count;
	size_t result;
	int character;
	int needed;
};

size_t zed_mbrtowc(wchar_t *, const char *, size_t, struct zed_state *);
char *zed_setlocale(int, const char *);
int *__libc_errno_location(void);
int zed_test_locale_open(const char *path, int flags, ...);
int issetugid(void);

static void check_case(const struct test_case *test);
static void check(const char *name, const char *what, long want, long got);

static const struct test_case cases[] = {
	/* ASCII is the same in both locales. */
	{ "utf8 A", "", "C.UTF-8", "Az", 2, 1, 'A', 0 },
	{ "c A", "", "C", "Az", 2, 1, 'A', 0 },
	{ "utf8 0x7f", "", "C.UTF-8", "\x7f", 1, 1, 0x7f, 0 },
	{ "c 0x7f", "", "C", "\x7f", 1, 1, 0x7f, 0 },
	{ "utf8 null", "", "C.UTF-8", "\0A", 2, 0, 0, 0 },
	{ "c null", "", "C", "\0A", 2, 0, 0, 0 },

	/* No byte is read when there is none to read. */
	{ "utf8 count 0", "", "C.UTF-8", "A", 0, PART, UNTOUCHED, 0 },
	{ "c count 0", "", "C", "A", 0, PART, UNTOUCHED, 0 },

	/* The bytes above ASCII are characters of the C locale only. */
	{ "utf8 0x80", "", "C.UTF-8", "\x80", 1, BAD, UNTOUCHED, 0 },
	{ "c 0x80", "", "C", "\x80", 1, 1, 0x80, 0 },
	{ "utf8 0xbf", "", "C.UTF-8", "\xbf", 1, BAD, UNTOUCHED, 0 },
	{ "utf8 0xc1", "", "C.UTF-8", "\xc1\x81", 2, BAD, UNTOUCHED, 0 },
	{ "c 0xff", "", "C", "\xff", 1, 1, 0xff, 0 },
	{ "utf8 two", "", "C.UTF-8", "\xc3\xa9", 2, 2, 0xe9, 0 },
	{ "utf8 three", "", "C.UTF-8", "\xe3\x81\x82", 3, 3, 0x3042, 0 },
	{ "utf8 four", "", "C.UTF-8", "\xf0\x90\x80\x80", 4, 4, 0x10000, 0 },
	{ "utf8 part", "", "C.UTF-8", "\xe3\x81", 2, PART, UNTOUCHED, 3 },

	/* A part of a character goes on; ASCII cannot follow it. */
	{ "utf8 rest", "\xe3\x81", "C.UTF-8", "\x82", 1, 1, 0x3042, 0 },
	{ "utf8 part then A", "\xe3\x81", "C.UTF-8", "A", 1, BAD, UNTOUCHED, 0 },
	{ "utf8 part then null", "\xc3", "C.UTF-8", "", 1, BAD, UNTOUCHED, 0 },
	{ "utf8 part then count 0", "\xc3", "C.UTF-8", "A", 0, PART, UNTOUCHED, 2 },

	/* A change to the C locale drops the part. */
	{ "part, then c A", "\xe3\x81", "C", "A", 1, 1, 'A', 0 },
	{ "part, then c 0x82", "\xe3\x81", "C", "\x82", 1, 1, 0x82, 0 },
};

/* How many checks ran and how many failed. */
static int checks;
static int failures;

int
main(void)
{
	size_t index;

	/* Runs every line of the table. */
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++)
		check_case(&cases[index]);

	/* Reports the count. */
	if (failures != 0) {
		printf("%d of %d checks failed\n", failures, checks);
		return 1;
	}
	printf("libc-mbrtowc-host-test: PASS (%d checks)\n", checks);
	return 0;
}

/* Makes the call of one line, with a place for the character and without. */
static void
check_case(
	const struct test_case *test)
{
	struct zed_state state;
	wchar_t character;
	size_t result;
	int stored;

	/* Once with a place for the character, and once without. */
	for (stored = 1; stored >= 0; stored--) {
		/* Reads the part that comes before in UTF-8. */
		memset(&state, 0, sizeof(state));
		if (zed_setlocale(ZED_LC_ALL, "C.UTF-8") == NULL)
			check(test->name, "setlocale", 1, 0);
		if (test->before[0] != '\0') {
			result = zed_mbrtowc(NULL, test->before, strlen(test->before), &state);
			check(test->name, "part before", (long)PART, (long)result);
		}

		/* Makes the call in its locale. */
		if (zed_setlocale(ZED_LC_ALL, test->locale) == NULL)
			check(test->name, "setlocale", 1, 0);
		character = UNTOUCHED;
		result = zed_mbrtowc(stored ? &character : NULL, test->bytes, test->count, &state);

		/* Compares what it gave. */
		check(test->name, "result", (long)test->result, (long)result);
		if (stored)
			check(test->name, "character", test->character, (long)character);
		check(test->name, "state", test->needed, state.needed);
	}
}

/* Counts a check and prints it when it fails. */
static void
check(
	const char *name,
	const char *what,
	long want,
	long got)
{
	/* A check that holds is only counted. */
	checks++;
	if (want == got)
		return;

	/* Shows the one that does not. */
	failures++;
	printf("FAIL %s: %s: want %ld got %ld\n", name, what, want, got);
}

/* The library's errno is the host's. */
int *
__libc_errno_location(void)
{
	return &errno;
}

/* No locale record is found: the two locales of the table are built in. */
int
zed_test_locale_open(
	const char *path,
	int flags,
	...)
{
	(void)path;
	(void)flags;
	errno = ZED_ENOENT;
	return -1;
}

/* The program runs with the rights of its caller. */
int
issetugid(void)
{
	return 0;
}
