/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A host test of what calendarsync says when the synchronization does not
 * work (userland/desktop/calendarsync/trouble.c): the changes that wait for
 * the user, the account that is a day behind, at most once a day for each,
 * and the file that keeps what was said.
 *
 * The argument is an empty directory for the files.  The clock is given,
 * and TZ is UTC, so that a day of the test is a day of the file.
 */

#include "userland/desktop/calendarsync/trouble.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define HOUR	3600
#define DAY	86400

/* 2027-01-15 08:00:00 UTC. */
#define NOW	1800000000

#define CHECK(condition)	check((condition), #condition, __LINE__)

static unsigned failures;
static unsigned checks;
static char notified[4096];

static void check(int held, const char *text, int line);
static void account_fill(struct cs_trouble_seen *seen, const char *id, const char *address, int64_t last);
static int look(const struct cs_trouble_seen *seen, size_t count, int64_t now, unsigned *what, size_t *which, size_t *changes);
static void said(const struct cs_trouble_seen *seen, unsigned what, int64_t now);
static void file_name(const char *directory, const char *name);
static void file_text(char *text, size_t room);
static void test_choices(const char *directory);
static void test_late(const char *directory);
static void test_quiet(const char *directory);
static void test_new_account(const char *directory);
static void test_restart(const char *directory);
static void test_two(const char *directory);
static void test_file(const char *directory);

/* Runs the cases and prints the result. */
int
main(
	int argc,
	char **argv)
{
	if (argc != 2) {
		fprintf(stderr, "usage: %s DIRECTORY\n", argv[0]);
		return 2;
	}

	test_choices(argv[1]);
	test_late(argv[1]);
	test_quiet(argv[1]);
	test_new_account(argv[1]);
	test_restart(argv[1]);
	test_two(argv[1]);
	test_file(argv[1]);

	if (failures != 0U) {
		printf("calendarsync-trouble: FAIL (%u)\n", failures);
		return 1;
	}
	printf("calendarsync-trouble: PASS (checks: %u)\n", checks);
	return 0;
}

/* Counts one expectation and names the one that does not hold. */
static void
check(
	int held,
	const char *text,
	int line)
{
	checks++;
	if (held != 0)
		return;

	failures++;
	printf("FAIL line %d: %s\n", line, text);
}

/* One account that is online, with no change waiting. */
static void
account_fill(
	struct cs_trouble_seen *seen,
	const char *id,
	const char *address,
	int64_t last)
{
	memset(seen, 0, sizeof(*seen));
	(void)snprintf(seen->id, sizeof(seen->id), "%s", id);
	(void)snprintf(seen->address, sizeof(seen->address), "%s", address);
	seen->last = last;
}

/* One look, with the answer's parts cleared first. */
static int
look(
	const struct cs_trouble_seen *seen,
	size_t count,
	int64_t now,
	unsigned *what,
	size_t *which,
	size_t *changes)
{
	int say;

	*what = 0U;
	*which = 99U;
	*changes = 99U;
	say = cs_trouble_look(notified, seen, count, now, what, which, changes);
	return say;
}

/* Records that something was said. */
static void
said(
	const struct cs_trouble_seen *seen,
	unsigned what,
	int64_t now)
{
	int error;

	error = cs_trouble_said(notified, seen, what, now);
	CHECK(error == 0);
}

/* Names the file of a case. */
static void
file_name(
	const char *directory,
	const char *name)
{
	(void)snprintf(notified, sizeof(notified), "%s/%s-notified", directory, name);
}

/* Reads the whole file; an empty text when there is none. */
static void
file_text(
	char *text,
	size_t room)
{
	FILE *file;
	size_t got;

	text[0] = '\0';
	file = fopen(notified, "rb");
	if (file == NULL)
		return;

	got = fread(text, 1, room - 1U, file);
	text[got] = '\0';
	(void)fclose(file);
}

/*
 * The changes that wait: said when their number grows, once a day.  The
 * account succeeds on each day of the case, so that it is never behind.
 */
static void
test_choices(
	const char *directory)
{
	struct cs_trouble_seen seen;
	unsigned what;
	size_t which;
	size_t changes;
	int say;

	file_name(directory, "choices");
	account_fill(&seen, "a1", "someone@example.org", NOW);

	/* Nothing waits: nothing to say. */
	say = look(&seen, 1U, NOW, &what, &which, &changes);
	CHECK(say == 0);

	/* The first change. */
	seen.choices = 1U;
	say = look(&seen, 1U, NOW, &what, &which, &changes);
	CHECK(say == 1);
	CHECK(what == CS_TROUBLE_CHOICES);
	CHECK(which == 0U);
	CHECK(changes == 1U);
	said(&seen, CS_TROUBLE_CHOICES, NOW);

	/* Another on the same day is not said again. */
	seen.choices = 2U;
	say = look(&seen, 1U, NOW + HOUR, &what, &which, &changes);
	CHECK(say == 0);

	/* The next day it is. */
	seen.last = NOW + DAY;
	say = look(&seen, 1U, NOW + DAY, &what, &which, &changes);
	CHECK(say == 1);
	CHECK(changes == 2U);
	said(&seen, CS_TROUBLE_CHOICES, NOW + DAY);

	/* The same number is not news, a day later either. */
	seen.last = NOW + 2 * DAY;
	say = look(&seen, 1U, NOW + 2 * DAY, &what, &which, &changes);
	CHECK(say == 0);

	/* Three, then two, then three: the last three is news again. */
	seen.choices = 3U;
	seen.last = NOW + 3 * DAY;
	say = look(&seen, 1U, NOW + 3 * DAY, &what, &which, &changes);
	CHECK(say == 1);
	said(&seen, CS_TROUBLE_CHOICES, NOW + 3 * DAY);
	seen.choices = 2U;
	seen.last = NOW + 4 * DAY;
	say = look(&seen, 1U, NOW + 4 * DAY, &what, &which, &changes);
	CHECK(say == 0);
	seen.choices = 3U;
	say = look(&seen, 1U, NOW + 4 * DAY + HOUR, &what, &which, &changes);
	CHECK(say == 1);
	CHECK(changes == 3U);
	said(&seen, CS_TROUBLE_CHOICES, NOW + 4 * DAY + HOUR);

	/* All chosen: forgotten, so the next one is said at once. */
	seen.choices = 0U;
	say = look(&seen, 1U, NOW + 4 * DAY + 2 * HOUR, &what, &which, &changes);
	CHECK(say == 0);
	seen.choices = 1U;
	say = look(&seen, 1U, NOW + 4 * DAY + 3 * HOUR, &what, &which, &changes);
	CHECK(say == 1);
	CHECK(changes == 1U);

	/* Not recorded as said, so it is said again at the next look. */
	say = look(&seen, 1U, NOW + 4 * DAY + 3 * HOUR, &what, &which, &changes);
	CHECK(say == 1);
}

/* A day without success: said once a day until a success. */
static void
test_late(
	const char *directory)
{
	struct cs_trouble_seen seen;
	unsigned what;
	size_t which;
	size_t changes;
	int say;

	file_name(directory, "late");
	account_fill(&seen, "a1", "someone@example.org", NOW - DAY + 1);

	/* One second short of a day. */
	say = look(&seen, 1U, NOW, &what, &which, &changes);
	CHECK(say == 0);

	/* A day. */
	say = look(&seen, 1U, NOW + 1, &what, &which, &changes);
	CHECK(say == 1);
	CHECK(what == CS_TROUBLE_LATE);
	CHECK(which == 0U);
	CHECK(changes == 0U);
	said(&seen, CS_TROUBLE_LATE, NOW + 1);

	/* Not again on the same day. */
	say = look(&seen, 1U, NOW + HOUR, &what, &which, &changes);
	CHECK(say == 0);

	/* Again the next day. */
	say = look(&seen, 1U, NOW + DAY, &what, &which, &changes);
	CHECK(say == 1);
	said(&seen, CS_TROUBLE_LATE, NOW + DAY);

	/* A success ends it. */
	seen.last = NOW + DAY + HOUR;
	say = look(&seen, 1U, NOW + DAY + 2 * HOUR, &what, &which, &changes);
	CHECK(say == 0);

	/* And a day after that success it is news again. */
	say = look(&seen, 1U, NOW + 2 * DAY + HOUR, &what, &which, &changes);
	CHECK(say == 1);
	CHECK(what == CS_TROUBLE_LATE);
}

/* The time offline, waiting for a sign-in or paused does not count. */
static void
test_quiet(
	const char *directory)
{
	struct cs_trouble_seen seen;
	unsigned what;
	size_t which;
	size_t changes;
	int say;

	file_name(directory, "quiet");
	account_fill(&seen, "a1", "someone@example.org", NOW - 3 * DAY);

	/* Offline for long: nothing. */
	seen.quiet = 1;
	say = look(&seen, 1U, NOW, &what, &which, &changes);
	CHECK(say == 0);
	say = look(&seen, 1U, NOW + DAY, &what, &which, &changes);
	CHECK(say == 0);

	/* Back: the day counts from now, not from the last success. */
	seen.quiet = 0;
	say = look(&seen, 1U, NOW + DAY + HOUR, &what, &which, &changes);
	CHECK(say == 0);
	say = look(&seen, 1U, NOW + 2 * DAY, &what, &which, &changes);
	CHECK(say == 0);
	say = look(&seen, 1U, NOW + 2 * DAY + HOUR, &what, &which, &changes);
	CHECK(say == 1);
	CHECK(what == CS_TROUBLE_LATE);

	/* Changes that wait are said while offline. */
	seen.quiet = 1;
	seen.choices = 1U;
	say = look(&seen, 1U, NOW + 3 * DAY, &what, &which, &changes);
	CHECK(say == 1);
	CHECK(what == CS_TROUBLE_CHOICES);
}

/* An account that never succeeded is not late at once. */
static void
test_new_account(
	const char *directory)
{
	struct cs_trouble_seen seen;
	unsigned what;
	size_t which;
	size_t changes;
	int say;

	file_name(directory, "new");
	account_fill(&seen, "a1", "someone@example.org", 0);

	say = look(&seen, 1U, NOW, &what, &which, &changes);
	CHECK(say == 0);
	say = look(&seen, 1U, NOW + DAY - 1, &what, &which, &changes);
	CHECK(say == 0);
	say = look(&seen, 1U, NOW + DAY, &what, &which, &changes);
	CHECK(say == 1);
	CHECK(what == CS_TROUBLE_LATE);
}

/* After a restart the daemon knows no success yet; the last one kept counts. */
static void
test_restart(
	const char *directory)
{
	struct cs_trouble_seen seen;
	unsigned what;
	size_t which;
	size_t changes;
	int64_t since;
	int say;

	file_name(directory, "restart");
	account_fill(&seen, "a1", "someone@example.org", NOW);

	say = look(&seen, 1U, NOW, &what, &which, &changes);
	CHECK(say == 0);

	/* Restarted: no success of this run, the last one an hour old. */
	seen.last = 0;
	say = look(&seen, 1U, NOW + HOUR, &what, &which, &changes);
	CHECK(say == 0);
	since = cs_trouble_since(notified, &seen, NOW + HOUR);
	CHECK(since == NOW);

	/* A day after that success it is late. */
	say = look(&seen, 1U, NOW + DAY, &what, &which, &changes);
	CHECK(say == 1);
	CHECK(what == CS_TROUBLE_LATE);
	since = cs_trouble_since(notified, &seen, NOW + DAY);
	CHECK(since == NOW);

	/* An account never succeeding says the time it is counted from. */
	file_name(directory, "never");
	say = look(&seen, 1U, NOW, &what, &which, &changes);
	CHECK(say == 0);
	since = cs_trouble_since(notified, &seen, NOW + DAY);
	CHECK(since == NOW);
}

/* Changes come before lateness, and one is said at a time. */
static void
test_two(
	const char *directory)
{
	struct cs_trouble_seen seen[2];
	unsigned what;
	size_t which;
	size_t changes;
	int say;

	file_name(directory, "two");
	account_fill(&seen[0], "a1", "someone@example.org", NOW - 2 * DAY);
	account_fill(&seen[1], "b2", "other@example.org", NOW);
	seen[1].choices = 4U;

	say = look(seen, 2U, NOW, &what, &which, &changes);
	CHECK(say == 1);
	CHECK(what == CS_TROUBLE_CHOICES);
	CHECK(which == 1U);
	CHECK(changes == 4U);
	said(&seen[1], CS_TROUBLE_CHOICES, NOW);

	say = look(seen, 2U, NOW, &what, &which, &changes);
	CHECK(say == 1);
	CHECK(what == CS_TROUBLE_LATE);
	CHECK(which == 0U);
	said(&seen[0], CS_TROUBLE_LATE, NOW);

	say = look(seen, 2U, NOW, &what, &which, &changes);
	CHECK(say == 0);
}

/* The file: readable by the user alone, no address in it, survives damage. */
static void
test_file(
	const char *directory)
{
	struct cs_trouble_seen seen;
	struct stat found;
	char text[4096];
	FILE *file;
	unsigned what;
	size_t which;
	size_t changes;
	int status;
	int say;

	file_name(directory, "file");
	account_fill(&seen, "a1b2c3d4e5f6", "someone@example.org", NOW);
	seen.choices = 1U;

	say = look(&seen, 1U, NOW, &what, &which, &changes);
	CHECK(say == 1);
	said(&seen, CS_TROUBLE_CHOICES, NOW);

	/* Only the user reads it, and neither the address nor the account's id is in it. */
	status = stat(notified, &found);
	CHECK(status == 0);
	CHECK((found.st_mode & 0777) == 0600);
	file_text(text, sizeof(text));
	CHECK(text[0] != '\0');
	CHECK(strstr(text, "someone") == NULL);
	CHECK(strstr(text, "example.org") == NULL);
	CHECK(strstr(text, "a1b2c3d4e5f6") == NULL);

	/* A restart does not say it again. */
	say = look(&seen, 1U, NOW + HOUR, &what, &which, &changes);
	CHECK(say == 0);

	/* A damaged file is not a crash; once said and written again, it holds. */
	file = fopen(notified, "wb");
	CHECK(file != NULL);
	if (file != NULL) {
		(void)fputs("{\"x\": [", file);
		(void)fclose(file);
	}
	say = look(&seen, 1U, NOW + HOUR, &what, &which, &changes);
	CHECK(say == 1);
	said(&seen, CS_TROUBLE_CHOICES, NOW + HOUR);
	say = look(&seen, 1U, NOW + 2 * HOUR, &what, &which, &changes);
	CHECK(say == 0);
}
