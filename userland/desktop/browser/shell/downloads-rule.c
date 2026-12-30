/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rule of the card of the downloads (downloads-rule.h): when it shows and
 * goes, and the sizes it writes.
 */

#include "shell/downloads-rule.h"

#include <stdio.h>

/* The step between one unit of a size and the next, and the largest size written whole in bytes. */
#define RULE_THOUSAND		1000.0

/* A value that would be written as "1000.0" goes to the next unit instead. */
#define RULE_ROUNDS_UP		999.95

/*
 * Takes one look at the card: started is whether a download began since the
 * last look, finished whether one ended well or badly (not canceled), toggled whether the person asked for the card (or to
 * close it), block what keeps it away, over whether the pointer is on it,
 * now_ms the time.  *timeout is in how many milliseconds to look again (-1:
 * no need).
 */
enum shell_downloads_change
shell_downloads_step(
	struct shell_downloads_rule *rule,
	int started,
	int finished,
	int toggled,
	enum shell_downloads_block block,
	int over,
	uint64_t now_ms,
	int *timeout)
{
	uint64_t passed;
	int left;

	*timeout = -1;

	/* Kept away: a card that shows goes, leaving the picture of one over it in place. */
	if (block != SHELL_DOWNLOADS_FREE) {
		if (!rule->showing)
			return SHELL_DOWNLOADS_NONE;
		rule->showing = 0;
		rule->asked = 0;
		rule->over = 0;
		if (block == SHELL_DOWNLOADS_COVERED)
			return SHELL_DOWNLOADS_GIVE_WAY;
		return SHELL_DOWNLOADS_HIDE;
	}

	/* The person's asking opens a closed card and closes an open one. */
	if (toggled) {
		if (rule->showing) {
			rule->showing = 0;
			rule->asked = 0;
			rule->over = 0;
			return SHELL_DOWNLOADS_HIDE;
		}

		/* Opened, and theirs to close. */
		rule->showing = 1;
		rule->asked = 1;
		rule->over = over;
		return SHELL_DOWNLOADS_SHOW;
	}

	/* A download that began or ended opens the card, or starts its time again. */
	if (started || finished) {
		if (!rule->showing) {
			rule->showing = 1;
			rule->asked = 0;
			rule->since = now_ms;
			rule->over = over;
			if (!over)
				*timeout = (int)SHELL_DOWNLOADS_CARD_MS;
			return SHELL_DOWNLOADS_SHOW;
		}

		/* The one that shows counts from now. */
		rule->since = now_ms;
	}

	/* A closed card and one the person opened have no time. */
	if (!rule->showing || rule->asked)
		return SHELL_DOWNLOADS_NONE;

	/* The pointer over it holds it; its time starts as the pointer leaves. */
	left = rule->over && !over;
	rule->over = over;
	if (over)
		return SHELL_DOWNLOADS_NONE;
	if (left)
		rule->since = now_ms;

	/* A clock that went back starts the time again, so that the card does not stay longer. */
	if (now_ms < rule->since)
		rule->since = now_ms;
	passed = now_ms - rule->since;
	if (passed >= SHELL_DOWNLOADS_CARD_MS) {
		rule->showing = 0;
		return SHELL_DOWNLOADS_HIDE;
	}

	/* Succeeded: it shows on until its time. */
	*timeout = (int)(SHELL_DOWNLOADS_CARD_MS - passed);
	return SHELL_DOWNLOADS_NONE;
}

/*
 * Writes a size as the card says it: in bytes below a thousand, else in KB,
 * MB or GB (thousands) with one decimal.
 */
void
shell_downloads_size(
	uint64_t bytes,
	char *out,
	size_t size)
{
	static const char *const units[] = { "KB", "MB", "GB" };
	double value;
	size_t unit;

	/* A small size whole. */
	if (bytes < (uint64_t)RULE_THOUSAND) {
		(void)snprintf(out, size, "%llu bytes", (unsigned long long)bytes);
		return;
	}

	/* The largest unit the size fills, the last one for all above it. */
	value = (double)bytes / RULE_THOUSAND;
	for (unit = 0U; unit + 1U < sizeof(units) / sizeof(units[0]) && value >= RULE_ROUNDS_UP; unit++)
		value /= RULE_THOUSAND;

	/* Succeeded: one decimal and the unit. */
	(void)snprintf(out, size, "%.1f %s", value, units[unit]);
}
