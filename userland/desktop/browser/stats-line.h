/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The lines of the program's diagnostic interface that tell the counters of
 * a view (browser_view_stats): the MARK lines of a navigation's marks and
 * the STATS line of every counter.  The window (shell/stats.c) writes them
 * to standard output and the headless modes (main.c) to standard error, in
 * one form, so that one reader reads both:
 *
 *   ZBROWSER MARK nav=N name=NAME t_ms=MS
 *   ZBROWSER STATS [final] t_ms=MS name=value ... [script.I.us=US script.I.url=URL ...]
 *
 * The functions are defined here, and not in a source of their own, because
 * the host build compiles main.c without the shell's directory: both
 * programs include this header and use every function of it.
 */

#ifndef KEILAND_BROWSER_STATS_LINE_H
#define KEILAND_BROWSER_STATS_LINE_H

#include <browser/browser.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* How many marks a navigation has (the marks the engine reports as "mark.<name>.us"). */
#define STATS_MARKS		8

/*
 * Names the mark of an index, as the engine reports it between "mark." and
 * ".us", or NULL for an index past the last mark.
 */
static __inline const char *
stats_mark_name(
	unsigned index)
{
	static const char *const names[STATS_MARKS] = {
		"first_byte",
		"parse_end",
		"dcl",
		"load",
		"commit_first",
		"commit_text",
		"commit_contentful",
		"present_first"
	};

	/* An index past the table has no mark. */
	if (index >= (unsigned)STATS_MARKS)
		return NULL;

	/* The name of the mark. */
	return names[index];
}

/*
 * Finds the item of a name in what browser_view_stats reported.
 *
 * Returns the item, or NULL when the engine did not report it (an item it
 * cannot tell is left out).
 */
static __inline const struct browser_stat *
stats_find(
	const struct browser_stats *stats,
	const char *name)
{
	unsigned index;
	int differs;

	/* Looks at each item. */
	for (index = 0;
	     index < stats->count;
	     index++) {
		differs = strcmp(stats->items[index].name, name);
		if (differs == 0)
			return &stats->items[index];
	}

	/* The engine did not report the name. */
	return NULL;
}

/*
 * Reads the value of the item of a name, or the value given for an item the
 * engine did not report.
 */
static __inline int64_t
stats_value(
	const struct browser_stats *stats,
	const char *name,
	int64_t missing)
{
	const struct browser_stat *item;

	/* The item the engine reported. */
	item = stats_find(stats, name);
	if (item == NULL)
		return missing;

	/* Its value. */
	return item->value;
}

/*
 * Writes the MARK line of one mark: the navigation's number, the mark's
 * name and the time in milliseconds with one decimal.
 */
static __inline void
stats_mark_line(
	FILE *out,
	int64_t navigation,
	const char *name,
	int64_t microseconds)
{
	/* One line, flushed so that a run that is killed leaves it. */
	fprintf(out, "ZBROWSER MARK nav=%lld name=%s t_ms=%.1f\n", (long long)navigation, name, (double)microseconds / 1000.0);
	fflush(out);
}

/*
 * Writes the MARK lines of the marks the navigation reached since the last
 * call.  *navigation and written keep what was written: the navigation's
 * number the marks belong to, and for each mark whether its line was
 * written; a new navigation starts them over.
 */
static __inline void
stats_marks_write(
	FILE *out,
	const struct browser_stats *stats,
	int64_t *navigation,
	int *written)
{
	char name[64];
	const struct browser_stat *item;
	const char *mark;
	unsigned index;
	int64_t current;

	/* A new navigation has none of its marks written. */
	current = stats_value(stats, "nav.count", 0);
	if (current != *navigation) {
		for (index = 0;
		     index < (unsigned)STATS_MARKS;
		     index++)
			written[index] = 0;
		*navigation = current;
	}

	/* Writes each mark that was reached and not written yet. */
	for (index = 0;
	     index < (unsigned)STATS_MARKS;
	     index++) {
		if (written[index])
			continue;
		mark = stats_mark_name(index);
		snprintf(name, sizeof(name), "mark.%s.us", mark);
		item = stats_find(stats, name);
		if (item == NULL)
			continue;
		stats_mark_line(out, current, mark, item->value);
		written[index] = 1;
	}
}

/*
 * Writes a script's URL with the bytes that would split the line into
 * words ("=", "%", a space, a control character) as %XX.
 */
static __inline void
stats_escaped(
	FILE *out,
	const char *text)
{
	const unsigned char *cursor;

	/* Each byte, as it is or escaped. */
	for (cursor = (const unsigned char *)text;
	     *cursor != '\0';
	     cursor++) {
		if (*cursor <= 0x20U || *cursor == 0x7fU || *cursor == '=' || *cursor == '%')
			fprintf(out, "%%%02X", (unsigned)*cursor);
		else
			fputc((int)*cursor, out);
	}
}

/*
 * Writes the STATS line: the word ("" or "final"), the time in
 * milliseconds since the program started counting, every item the engine
 * reported, then the items the program counted itself (extra), and last the
 * scripts that ran longest.  The line is one line, flushed.
 */
static __inline void
stats_line_write(
	FILE *out,
	const struct browser_stats *stats,
	const char *word,
	uint64_t elapsed_us,
	const struct browser_stat *extra,
	unsigned extra_count)
{
	unsigned index;

	/* The head of the line. */
	fputs("ZBROWSER STATS", out);
	if (word[0] != '\0')
		fprintf(out, " %s", word);
	fprintf(out, " t_ms=%llu", (unsigned long long)(elapsed_us / 1000U));

	/* The engine's items, in the order it reported them. */
	for (index = 0;
	     index < stats->count;
	     index++)
		fprintf(out, " %s=%lld", stats->items[index].name, (long long)stats->items[index].value);

	/* The program's own items. */
	for (index = 0;
	     index < extra_count;
	     index++)
		fprintf(out, " %s=%lld", extra[index].name, (long long)extra[index].value);

	/* The scripts that ran longest. */
	for (index = 0;
	     index < stats->script_count;
	     index++) {
		fprintf(out, " script.%u.us=%lld script.%u.url=", index, (long long)stats->scripts[index].microseconds, index);
		stats_escaped(out, stats->scripts[index].url);
	}

	/* The end of the line, flushed. */
	fputc('\n', out);
	fflush(out);
}

#endif
