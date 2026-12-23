/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of what the desktop's log lines say of a typed text
 * (userland/desktop/typed-log.h): its length in bytes, without a byte of
 * it, unless KL_LOG_TEXT is exactly 1, when it is the text itself.
 *
 * cc -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *    -I. tests/typed-log-host-test.c -o <out> && <out>
 */

#include "userland/desktop/typed-log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned failures;

/* Reports a failed check. */
static void
check(int condition, const char *what)
{
	if (condition == 0) {
		printf("FAIL %s\n", what);
		failures++;
	}
}

/* Checks that a text is said by its length alone. */
static void
check_hidden(const char *text, const char *length, const char *what)
{
	char room[TYPED_LOG_ROOM];
	const char *said;
	size_t at;
	int differs;

	said = typed_log_text(room, text);
	check(said == room, what);
	differs = strcmp(said, length);
	check(differs == 0, what);

	/* No byte of the text's is in what is said ("<", digits and ">" aside). */
	if (text == NULL)
		return;
	for (at = 0; text[at] != '\0'; at++) {
		if (text[at] == '<' || text[at] == '>' || (text[at] >= '0' && text[at] <= '9'))
			continue;
		check(strchr(said, text[at]) == NULL, what);
	}
}

/* The values of KL_LOG_TEXT that leave the texts out. */
static void
check_values_hiding(const char *value)
{
	if (value == NULL) {
		(void)unsetenv("KL_LOG_TEXT");
	} else {
		(void)setenv("KL_LOG_TEXT", value, 1);
	}

	check(typed_log_shown() == 0, "not shown");
	check_hidden("hunter2", "<7>", "a password");
	check_hidden("", "<0>", "an empty text");
	check_hidden(NULL, "<0>", "no text");

	/* Three kana of three bytes each. */
	check_hidden("\xe3\x81\x82\xe3\x81\x84\xe3\x81\x86", "<9>", "Japanese in bytes");
}

int
main(void)
{
	static char large[100001];
	const char *said;
	char room[TYPED_LOG_ROOM];
	const char *typed;
	int differs;

	check_values_hiding(NULL);
	check_values_hiding("");
	check_values_hiding("0");
	check_values_hiding("11");
	check_values_hiding("yes");
	check_values_hiding(" 1");

	/* A long text. */
	memset(large, 'a', sizeof(large) - 1U);
	large[sizeof(large) - 1U] = '\0';
	check_hidden(large, "<100000>", "a long text");

	/* Exactly 1 asks for the texts: the text itself, as it was given. */
	(void)setenv("KL_LOG_TEXT", "1", 1);
	check(typed_log_shown() == 1, "shown");
	typed = "hunter2";
	said = typed_log_text(room, typed);
	check(said == typed, "the text itself");
	said = typed_log_text(room, "");
	differs = strcmp(said, "");
	check(differs == 0, "an empty text as it is");
	said = typed_log_text(room, NULL);
	differs = strcmp(said, "");
	check(differs == 0, "no text as the empty one");

	printf(failures == 0U ? "typed-log-host-test: PASS\n" : "typed-log-host-test: FAIL\n");
	return failures != 0U;
}
