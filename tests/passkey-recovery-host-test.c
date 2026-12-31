/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the recovery code of an account without a password
 * (userland/base/passkey/recovery.c): making a code, reading one as a person
 * typed it, and the account's line of /etc/passkey.
 *
 * Every code buffer is a block of exactly PASSKEY_RECOVERY_SIZE bytes on the
 * heap, so that a write past it is caught by the sanitizer.
 *
 * Build and run with tests/passkey-recovery-host-test.sh.
 */

#include "userland/base/passkey/recovery.h"

#include <crypt.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The characters a code is made of, and how many codes are made. */
#define TEST_CHARACTERS	"0123456789ABCDEFGHJKMNPQRSTVWXYZ"
#define TEST_CODES	1000U

/* A typed text and what it is read as; NULL for one that is refused. */
struct test_typed {
	const char *text;
	const char *code;
};

/* The checks run and failed. */
static int test_checks;
static int test_failures;

static char *code_buffer(void);
static void check(int good, const char *what, const char *text);
static void check_made(void);
static void check_typed(const char *text, const char *expected);
static void check_every_byte(void);
static void check_line(void);
static void check_line_refused(const char *code);

int
main(
	void)
{
	static const struct test_typed typed[] = {
		/* As it is kept, and every character of the 32. */
		{ "K7QM4TXA9HDW2VRCP6NE", "K7QM4TXA9HDW2VRCP6NE" },
		{ "0123456789ABCDEFGHJK", "0123456789ABCDEFGHJK" },
		{ "MNPQRSTVWXYZ01234567", "MNPQRSTVWXYZ01234567" },
		/* In groups of four, with spaces or hyphens, any number of them anywhere. */
		{ "K7QM 4TXA 9HDW 2VRC P6NE", "K7QM4TXA9HDW2VRCP6NE" },
		{ "K7QM-4TXA-9HDW-2VRC-P6NE", "K7QM4TXA9HDW2VRCP6NE" },
		{ "  K7QM4TXA9HDW2VRCP6NE  ", "K7QM4TXA9HDW2VRCP6NE" },
		{ "- -K-7--Q  M4TXA9HDW2VRCP6NE-", "K7QM4TXA9HDW2VRCP6NE" },
		/* In small letters. */
		{ "k7qm 4txa 9hdw 2vrc p6ne", "K7QM4TXA9HDW2VRCP6NE" },
		/* O is 0; I and L are 1. */
		{ "OoIiLl23456789ABCDEF", "00111123456789ABCDEF" },
		/* 19 and 21 characters, none, only the ones left out. */
		{ "K7QM4TXA9HDW2VRCP6N", NULL },
		{ "K7QM4TXA9HDW2VRCP6NE0", NULL },
		{ "K7QM 4TXA 9HDW 2VRC P6N-", NULL },
		{ "", NULL },
		{ "    - - -", NULL },
		/* U has no reading; neither have other characters, a tab or a byte that is not ASCII. */
		{ "U7QM4TXA9HDW2VRCP6NE", NULL },
		{ "K7QM4TXA9HDW2VRCP6Nu", NULL },
		{ "K7QM4TXA9HDW2VRCP6N_", NULL },
		{ "K7QM4TXA9HDW2VRCP6NE.", NULL },
		{ "K7QM\t4TXA9HDW2VRCP6NE", NULL },
		{ "K7QM4TXA9HDW2VRCP6N\xc3\xa9", NULL },
		{ "\xff""7QM4TXA9HDW2VRCP6NE", NULL }
	};
	size_t index;

	/* The codes made. */
	check_made();

	/* What is typed, and each single byte. */
	for (index = 0U; index < sizeof(typed) / sizeof(typed[0]); index++)
		check_typed(typed[index].text, typed[index].code);
	check_every_byte();

	/* The account's line. */
	check_line();

	/* The result. */
	if (test_failures != 0) {
		printf("passkey-recovery-host-test: FAIL (%d of %d checks)\n", test_failures, test_checks);
		return 1;
	}
	printf("passkey-recovery-host-test: PASS (%d checks)\n", test_checks);
	return 0;
}

/* Gives a block for one code, filled with bytes a code has none of. */
static char *
code_buffer(
	void)
{
	char *code;

	/* Exactly a code and its NUL. */
	code = malloc(PASSKEY_RECOVERY_SIZE);
	if (code == NULL) {
		printf("FAIL: no memory\n");
		exit(2);
	}
	memset(code, '?', PASSKEY_RECOVERY_SIZE);
	return code;
}

/* Records one check. */
static void
check(
	int good,
	const char *what,
	const char *text)
{
	test_checks++;
	if (!good) {
		test_failures++;
		printf("FAIL: %s (\"%s\")\n", what, text);
	}
}

/*
 * Makes many codes: each is 20 of the 32 characters, no two are the same
 * (100 random bits), and every one of the 32 appears among their 20000.
 */
static void
check_made(
	void)
{
	static char codes[TEST_CODES][PASSKEY_RECOVERY_SIZE];
	unsigned seen[256];
	char *code;
	size_t length;
	size_t spanned;
	size_t made;
	size_t other;
	size_t place;
	int error;
	int same;

	/* Each code, made into a block of its own size. */
	memset(seen, 0, sizeof(seen));
	for (made = 0U; made < TEST_CODES; made++) {
		code = code_buffer();
		error = passkey_recovery_make(code);
		check(error == 0, "a code is made", "");
		length = strnlen(code, PASSKEY_RECOVERY_SIZE);
		check(length == 20U, "a made code has 20 characters", code);
		spanned = strspn(code, TEST_CHARACTERS);
		check(spanned == 20U, "a made code has only the 32 characters", code);
		for (place = 0U; place < length; place++)
			seen[(unsigned char)code[place]]++;
		memcpy(codes[made], code, PASSKEY_RECOVERY_SIZE);
		free(code);
	}

	/* No two the same. */
	for (made = 0U; made < TEST_CODES; made++) {
		for (other = made + 1U; other < TEST_CODES; other++) {
			same = strcmp(codes[made], codes[other]);
			if (same == 0)
				break;
		}
		check(other == TEST_CODES, "a made code is not made again", codes[made]);
	}

	/* All 32 used. */
	for (place = 0U; TEST_CHARACTERS[place] != '\0'; place++)
		check(seen[(unsigned char)TEST_CHARACTERS[place]] != 0U, "every character of the 32 appears", TEST_CHARACTERS + place);
}

/* Reads one typed text: the code expected, or a refusal that leaves no code. */
static void
check_typed(
	const char *text,
	const char *expected)
{
	char *code;
	int error;
	int same;

	/* The reading. */
	code = code_buffer();
	error = passkey_recovery_normalize(text, code);

	/* Refused with nothing kept, or read as expected. */
	if (expected == NULL) {
		check(error == EINVAL, "a text that cannot be a code is refused", text);
		check(code[0] == '\0', "a refused text leaves no code", text);
	} else {
		check(error == 0, "a code is read", text);
		same = strncmp(code, expected, PASSKEY_RECOVERY_SIZE);
		check(same == 0, "a code is read as it is kept", text);
	}
	free(code);
}

/*
 * Puts every byte after 19 characters of a code: the digits and every letter
 * but U are read, and nothing else is (a space or a hyphen leaves 19).
 */
static void
check_every_byte(
	void)
{
	static const char read[] = "0123456789ABCDEFGHIJKLMNOPQRSTVWXYZabcdefghijklmnopqrstvwxyz";
	char text[PASSKEY_RECOVERY_SIZE];
	char *code;
	const char *found;
	int byte;
	int error;
	int expected;

	/* Each byte but the NUL, which ends a text. */
	for (byte = 1; byte < 256; byte++) {
		memset(text, '0', 19U);
		text[19] = (char)byte;
		text[20] = '\0';
		expected = EINVAL;
		found = strchr(read, byte);
		if (found != NULL)
			expected = 0;
		code = code_buffer();
		error = passkey_recovery_normalize(text, code);
		check(error == expected, "a byte is read only when it is one of a code's", text);
		free(code);
	}
}

/* Makes the line of a code, and refuses a code not as it is kept and a line that does not fit. */
static void
check_line(
	void)
{
	static const char code[] = "K7QM4TXA9HDW2VRCP6NE";
	static const char start[] = "pk:1501:recovery:$6$";
	char line[512];
	const char *hash;
	const char *made;
	const char *found;
	size_t length;
	int error;
	int same;

	/* The line: the name, the user ID, the kind, then the hash, and not the code itself. */
	error = passkey_recovery_line("pk", 1501U, code, line, sizeof(line));
	check(error == 0, "a line is made", code);
	same = strncmp(line, start, strlen(start));
	check(same == 0, "a line begins with the account and a SHA-512 crypt hash", line);
	found = strstr(line, code);
	check(found == NULL, "a line does not hold the code", line);

	/* The hash is the code's, and no other's. */
	hash = line + strlen("pk:1501:recovery:");
	made = crypt(code, hash);
	same = -1;
	if (made != NULL)
		same = strcmp(made, hash);
	check(same == 0, "the line's hash is the code's", line);
	made = crypt("K7QM4TXA9HDW2VRCP6NF", hash);
	same = -1;
	if (made != NULL)
		same = strcmp(made, hash);
	check(same != 0, "another code does not fit the hash", line);

	/* A code not as it is kept is not hashed. */
	check_line_refused("K7QM 4TXA 9HDW 2VRC P6NE");
	check_line_refused("k7qm4txa9hdw2vrcp6ne");
	check_line_refused("O7QM4TXA9HDW2VRCP6NE");
	check_line_refused("K7QM4TXA9HDW2VRCP6N");
	check_line_refused("U7QM4TXA9HDW2VRCP6NE");
	check_line_refused("");

	/* One byte too little for the line and its NUL, then just enough (a hash of these rounds is always as long). */
	length = strlen(line);
	error = passkey_recovery_line("pk", 1501U, code, line, length);
	check(error == ENAMETOOLONG, "a line that does not fit is refused", code);
	error = passkey_recovery_line("pk", 1501U, code, line, length + 1U);
	check(error == 0, "a line that just fits is made", code);
}

/* Refuses the line of a text that is not a code as it is kept. */
static void
check_line_refused(
	const char *code)
{
	char line[512];
	int error;

	error = passkey_recovery_line("pk", 1501U, code, line, sizeof(line));
	check(error == EINVAL, "no line for a text that is not a code as it is kept", code);
}
