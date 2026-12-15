/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the PC/AT early console's copy of its text on the host.
 *
 * It checks that the characters are kept in order and end in a NUL, that
 * a NUL is not kept, that a character past the end of the copy is counted
 * and not kept (and the copy stays whole), and that the count does not wrap.
 *
 * Build and run from the top of the tree:
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -Iinclude -Isrc \
 *      -fsanitize=address,undefined -fno-sanitize-recover=all \
 *      src/hal/x86_64/bsp-pcat/early-log.c \
 *      tests/pcat-early-log-host-test.c -o build/tmp/pcat-early-log-host-test
 *   build/tmp/pcat-early-log-host-test
 *
 * The last line is "pcat-early-log-host-test: PASS".
 */

#include <stdio.h>
#include <string.h>

#include "hal/x86_64/bsp-pcat/early-log.h"

/* The checks that failed. */
static unsigned failures;

/* Reports a failed check. */
static void
expect(
	int condition,
	const char *what)
{
	/* A check that holds needs no report. */
	if (condition)
		return;
	printf("FAIL: %s\n", what);
	failures++;
}

/* Puts a text in the copy a character at a time. */
static void
put_text(
	struct pcat_early_log *log,
	const char *text)
{
	/* Each character in order. */
	while (*text != '\0') {
		pcat_early_log_put(log, (unsigned char)*text);
		text++;
	}
}

/* Characters are kept in order, with a NUL after them. */
static void
test_keeps_text(void)
{
	static struct pcat_early_log log;

	/* The room starts with other bytes, so the NUL has to be written. */
	memset(log.text, 'Z', sizeof(log.text));
	put_text(&log, "boot: one\nboot: two\n");
	expect(strcmp(log.text, "boot: one\nboot: two\n") == 0, "the text is kept in order");
	expect(log.used == 20U, "the used count");
	expect(log.lost == 0U, "nothing is lost");
}

/* A NUL is not kept. */
static void
test_nul(void)
{
	static struct pcat_early_log log;

	pcat_early_log_put(&log, 'a');
	pcat_early_log_put(&log, 0);
	pcat_early_log_put(&log, 'b');
	expect(strcmp(log.text, "ab") == 0, "a NUL is not kept");
	expect(log.lost == 0U, "a NUL is not lost");
}

/* The characters that do not fit are counted, and the first ones stay. */
static void
test_full(void)
{
	static struct pcat_early_log log;
	unsigned index;

	for (index = 0; index < PCAT_EARLY_LOG_BYTES + 5U; index++)
		pcat_early_log_put(&log, 'a' + (int)(index % 26U));
	expect(log.used == PCAT_EARLY_LOG_BYTES, "the copy holds its size");
	expect(log.lost == 5U, "the five that did not fit are counted");
	expect(strlen(log.text) == PCAT_EARLY_LOG_BYTES, "the text ends after the last kept character");
	expect(log.text[0] == 'a' && log.text[PCAT_EARLY_LOG_BYTES - 1U] == (char)('a' + (PCAT_EARLY_LOG_BYTES - 1U) % 26U),
	    "the first characters are the ones kept");
}

/* The count of lost characters stops at its largest value. */
static void
test_lost_saturates(void)
{
	static struct pcat_early_log log;

	log.used = PCAT_EARLY_LOG_BYTES;
	log.lost = UINT32_MAX;
	pcat_early_log_put(&log, 'x');
	expect(log.lost == UINT32_MAX, "the count does not wrap");
}

/* A missing copy is ignored. */
static void
test_missing(void)
{
	pcat_early_log_put(NULL, 'x');
	expect(1, "a missing copy is ignored");
}

int
main(void)
{
	test_keeps_text();
	test_nul();
	test_full();
	test_lost_saturates();
	test_missing();
	if (failures != 0U) {
		printf("pcat-early-log-host-test: FAIL %u\n", failures);
		return 1;
	}
	printf("pcat-early-log-host-test: PASS\n");
	return 0;
}
