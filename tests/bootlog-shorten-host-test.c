/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of how a full boot log makes room: the start stays, the end
 * goes on after it.
 *
 *   cc -std=c99 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *      tests/bootlog-shorten-host-test.c userland/base/bootlog/log-file.c \
 *      -o build/tmp/bootlog-shorten && build/tmp/bootlog-shorten build/tmp
 */

#include "userland/base/bootlog/log-file.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>

#define MAXIMUM 100U
#define KEEP 40U

static int failed;

static void check(const char *name, int held);

/*
 * Runs the checks in the directory named by the operand.
 */
int
main(
	int argc,
	char **argv)
{
	char path[256];
	char text[MAXIMUM];
	char back[2U * MAXIMUM];
	uint64_t size;
	ssize_t count;
	int descriptor;
	int answer;

	/* Makes a file that is appended to, as the service's is. */
	snprintf(path, sizeof(path), "%s/bootlog-shorten.%d", argc > 1 ? argv[1] : ".", (int)getpid());
	descriptor = open(path, O_RDWR | O_CREAT | O_EXCL | O_APPEND, 0600);
	if (descriptor < 0) {
		perror(path);
		return 1;
	}
	(void)unlink(path);

	/* Text that just fits leaves the file alone. */
	memset(text, 'a', sizeof(text));
	answer = bootlog_file_append(descriptor, "", text, 60U);
	check("the first append", answer == 0);
	size = 60U;
	answer = bootlog_file_shorten(descriptor, MAXIMUM, KEEP, &size, 40U);
	check("text that fits", answer == 0 && size == 60U);

	/* One byte more cuts the file to its start. */
	answer = bootlog_file_shorten(descriptor, MAXIMUM, KEEP, &size, 41U);
	check("text that does not fit", answer == 1 && size == KEEP);

	/* The next text follows the start. */
	memset(text, 'b', sizeof(text));
	answer = bootlog_file_append(descriptor, "|", text, 10U);
	check("the append after it", answer == 0);
	count = pread(descriptor, back, sizeof(back), 0);
	check("the size", count == (ssize_t)KEEP + 11);
	check("the start and the end", count > (ssize_t)KEEP && back[KEEP - 1U] == 'a' && back[KEEP] == '|' && back[KEEP + 1U] == 'b');

	/* A file of only its start has nothing to give up. */
	size = KEEP;
	answer = bootlog_file_shorten(descriptor, MAXIMUM, KEEP, &size, 1000U);
	check("a file of only its start", answer == 0 && size == KEEP);

	/* A size already past the maximum does not wrap around. */
	size = MAXIMUM + 1U;
	answer = bootlog_file_shorten(descriptor, MAXIMUM, KEEP, &size, 0U);
	check("a file past the maximum", answer == 1 && size == KEEP);

	/* Reports the result. */
	(void)close(descriptor);
	if (failed)
		return 1;
	printf("bootlog-shorten: PASS\n");
	return 0;
}

/* Reports a check that did not hold. */
static void
check(
	const char *name,
	int held)
{
	/* A check that holds says nothing. */
	if (held)
		return;

	/* Names the one that failed. */
	printf("FAIL: %s\n", name);
	failed = 1;
}
