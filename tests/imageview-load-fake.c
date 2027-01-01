/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The fake keiland-preview of tests/imageview-load-host-test.sh: its input
 * (fd 0) is a picture's first eight bytes, which Image Viewer looks at, and
 * then a word that says how the program ends.
 */

#include "userland/desktop/preview/preview.h"

#include <signal.h>
#include <string.h>
#include <unistd.h>

/* The bytes before the word. */
#define FAKE_HEAD	8

/* One word and the status the program ends with when it is the input's. */
struct fake_word {
	const char *word;
	int status;
};

/* The words that only end with a status. */
static const struct fake_word fake_words[] = {
	{ "unknown", PREVIEW_UNKNOWN },
	{ "damaged", PREVIEW_DAMAGED },
	{ "large", PREVIEW_TOO_LARGE },
	{ "memory", PREVIEW_NO_MEMORY },
	{ "output", PREVIEW_NO_OUTPUT },
	{ "unsupported", PREVIEW_UNSUPPORTED },
	{ "usage", PREVIEW_USAGE },
	{ "nosandbox", PREVIEW_NO_SANDBOX }
};

/*
 * Reads the word and does what it asks for.
 */
int
main(void)
{
	static unsigned char zeros[64];
	char input[64];
	const char *word;
	ssize_t got;
	size_t index;
	int same;

	/* The eight bytes, then the word up to the line's end. */
	memset(input, 0, sizeof(input));
	got = read(0, input, sizeof(input) - 1U);
	if (got <= FAKE_HEAD)
		return PREVIEW_USAGE;
	word = input + FAKE_HEAD;
	input[FAKE_HEAD + strcspn(word, "\n")] = '\0';

	/* A word that only ends the program. */
	for (index = 0U; index < sizeof(fake_words) / sizeof(fake_words[0]); index++) {
		same = strcmp(word, fake_words[index].word);
		if (same == 0)
			return fake_words[index].status;
	}

	/* Ended by a signal of a crash, or by the kernel. */
	same = strcmp(word, "signal");
	if (same == 0)
		(void)raise(SIGABRT);
	same = strcmp(word, "killed");
	if (same == 0)
		(void)raise(SIGKILL);

	/* Says it made a view and wrote nothing of one. */
	same = strcmp(word, "nothing");
	if (same == 0)
		return PREVIEW_OK;

	/* Says it made a view and wrote bytes that are not one. */
	same = strcmp(word, "garbage");
	if (same == 0) {
		got = write(1, zeros, sizeof(zeros));
		if (got != (ssize_t)sizeof(zeros))
			return PREVIEW_NO_OUTPUT;
		return PREVIEW_OK;
	}

	/* Says nothing and does not end. */
	same = strcmp(word, "sleep");
	if (same == 0) {
		for (;;)
			(void)sleep(100U);
	}

	/* A word it does not know. */
	return PREVIEW_USAGE;
}
