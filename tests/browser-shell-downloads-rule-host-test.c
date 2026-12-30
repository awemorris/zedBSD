/*
 * Checks the rule of the card of the downloads and the sizes it writes
 * (userland/desktop/browser/shell/downloads-rule.c) on a clock of its own.
 * The times and the texts are worked out from the rule: a card that opened by
 * itself goes 4000 ms after it opened, and after the pointer left it.
 *
 * Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
 */

#include "shell/downloads-rule.h"

#include <stdio.h>
#include <string.h>

static int failures;

static void check(const char *what, int holds);
static void check_size(uint64_t bytes, const char *wanted);
static enum shell_downloads_change step(struct shell_downloads_rule *rule, int started, int finished, int toggled, enum shell_downloads_block block,
    int over, uint64_t now, int *timeout);

int
main(void)
{
	struct shell_downloads_rule rule;
	enum shell_downloads_change change;
	int timeout;

	/* A download opens the card, which goes 4000 ms later. */
	memset(&rule, 0, sizeof(rule));
	change = step(&rule, 0, 0, 0, SHELL_DOWNLOADS_FREE, 0, 100, &timeout);
	check("nothing shows at first", change == SHELL_DOWNLOADS_NONE && timeout == -1);
	change = step(&rule, 1, 0, 0, SHELL_DOWNLOADS_FREE, 0, 1000, &timeout);
	check("a start shows it", change == SHELL_DOWNLOADS_SHOW && timeout == 4000);
	change = step(&rule, 0, 0, 0, SHELL_DOWNLOADS_FREE, 0, 4999, &timeout);
	check("still there a moment before", change == SHELL_DOWNLOADS_NONE && timeout == 1);
	change = step(&rule, 0, 0, 0, SHELL_DOWNLOADS_FREE, 0, 5000, &timeout);
	check("gone after its time", change == SHELL_DOWNLOADS_HIDE && timeout == -1);

	/* An end while it shows starts its time again. */
	change = step(&rule, 0, 1, 0, SHELL_DOWNLOADS_FREE, 0, 6000, &timeout);
	check("an end shows it", change == SHELL_DOWNLOADS_SHOW);
	change = step(&rule, 0, 1, 0, SHELL_DOWNLOADS_FREE, 0, 9000, &timeout);
	check("another end keeps it", change == SHELL_DOWNLOADS_NONE && timeout == 4000);
	change = step(&rule, 0, 0, 0, SHELL_DOWNLOADS_FREE, 0, 12999, &timeout);
	check("counted from the last", change == SHELL_DOWNLOADS_NONE && timeout == 1);

	/* The pointer over it holds it, and it goes 4000 ms after the pointer left. */
	change = step(&rule, 0, 0, 0, SHELL_DOWNLOADS_FREE, 1, 12999, &timeout);
	check("held under the pointer", change == SHELL_DOWNLOADS_NONE && timeout == -1);
	change = step(&rule, 0, 0, 0, SHELL_DOWNLOADS_FREE, 1, 60000, &timeout);
	check("held long", change == SHELL_DOWNLOADS_NONE && timeout == -1);
	change = step(&rule, 0, 0, 0, SHELL_DOWNLOADS_FREE, 0, 61000, &timeout);
	check("its time from the leave", change == SHELL_DOWNLOADS_NONE && timeout == 4000);
	change = step(&rule, 0, 0, 0, SHELL_DOWNLOADS_FREE, 0, 65000, &timeout);
	check("gone after the leave", change == SHELL_DOWNLOADS_HIDE);

	/* One the person opened stays, a start or end not giving it a time, until they close it. */
	change = step(&rule, 0, 0, 1, SHELL_DOWNLOADS_FREE, 0, 70000, &timeout);
	check("asked for", change == SHELL_DOWNLOADS_SHOW && timeout == -1);
	change = step(&rule, 1, 0, 0, SHELL_DOWNLOADS_FREE, 0, 71000, &timeout);
	check("stays past a start", change == SHELL_DOWNLOADS_NONE && timeout == -1);
	change = step(&rule, 0, 0, 0, SHELL_DOWNLOADS_FREE, 0, 200000, &timeout);
	check("stays long", change == SHELL_DOWNLOADS_NONE);
	change = step(&rule, 0, 0, 1, SHELL_DOWNLOADS_FREE, 0, 200001, &timeout);
	check("closed by asking again", change == SHELL_DOWNLOADS_HIDE);

	/* Another card takes its place; the page's full screen takes it away; neither lets it open. */
	change = step(&rule, 1, 0, 0, SHELL_DOWNLOADS_FREE, 0, 300000, &timeout);
	check("shows again", change == SHELL_DOWNLOADS_SHOW);
	change = step(&rule, 0, 0, 0, SHELL_DOWNLOADS_COVERED, 0, 300100, &timeout);
	check("gives way to a card", change == SHELL_DOWNLOADS_GIVE_WAY);
	change = step(&rule, 1, 0, 0, SHELL_DOWNLOADS_COVERED, 0, 300200, &timeout);
	check("not opened over a card", change == SHELL_DOWNLOADS_NONE);
	change = step(&rule, 0, 0, 1, SHELL_DOWNLOADS_FULLSCREEN, 0, 300300, &timeout);
	check("not opened on a full screen", change == SHELL_DOWNLOADS_NONE);
	change = step(&rule, 0, 0, 1, SHELL_DOWNLOADS_FREE, 0, 300400, &timeout);
	check("opened after", change == SHELL_DOWNLOADS_SHOW);
	change = step(&rule, 0, 0, 0, SHELL_DOWNLOADS_FULLSCREEN, 0, 300500, &timeout);
	check("taken away by a full screen", change == SHELL_DOWNLOADS_HIDE);

	/* A clock that goes back counts from where it went back. */
	change = step(&rule, 1, 0, 0, SHELL_DOWNLOADS_FREE, 0, 400000, &timeout);
	change = step(&rule, 0, 0, 0, SHELL_DOWNLOADS_FREE, 0, 1000, &timeout);
	check("a clock gone back", change == SHELL_DOWNLOADS_NONE && timeout == 4000);

	/* The sizes. */
	check_size(0, "0 bytes");
	check_size(999, "999 bytes");
	check_size(1000, "1.0 KB");
	check_size(1500000, "1.5 MB");
	check_size(999949, "999.9 KB");
	check_size(999950, "1.0 MB");
	check_size(40000000000ULL, "40.0 GB");
	check_size(5000000000000ULL, "5000.0 GB");

	if (failures != 0) {
		printf("browser-shell-downloads-rule-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("browser-shell-downloads-rule-host-test: PASS\n");
	return 0;
}

/* Counts and says a check that does not hold. */
static void
check(
	const char *what,
	int holds)
{
	if (holds)
		return;
	printf("FAIL %s\n", what);
	failures++;
}

/* Checks the text of one size. */
static void
check_size(
	uint64_t bytes,
	const char *wanted)
{
	char text[32];

	shell_downloads_size(bytes, text, sizeof(text));
	if (strcmp(text, wanted) == 0)
		return;
	printf("FAIL size %llu: \"%s\", wanted \"%s\"\n", (unsigned long long)bytes, text, wanted);
	failures++;
}

/* Takes one step of the rule. */
static enum shell_downloads_change
step(
	struct shell_downloads_rule *rule,
	int started,
	int finished,
	int toggled,
	enum shell_downloads_block block,
	int over,
	uint64_t now,
	int *timeout)
{
	return shell_downloads_step(rule, started, finished, toggled, block, over, now, timeout);
}
