/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs on the host the part of volumed that decides what becomes of the
 * mount of a pulled-out volume, and that tries the ones still in use again
 * (userland/base/volumed/lost.c).  The forced unmount is played by a
 * function that answers the errno a check chooses.
 *
 * Build and run it with tests/volumed-lost-host-test.sh.  The last line of
 * a run that passes is "volumed-lost-host-test: PASS".
 */

#include "userland/base/volumed/volumed.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			failures++;					\
		}							\
	} while (0)

/* How many checks failed. */
static unsigned failures;

/* What the play of the unmount answers, how often it was asked, and the path it was asked for last. */
static int answer;
static unsigned asked;
static char asked_path[VOLUMED_PATH_MAX];

/* The time of the checks, which only moves forward. */
static uint64_t now;

static int release(const char *path);
static int release_first(const char *path);
static void empty(void);
static void check_decide(void);
static void check_busy_then_free(void);
static void check_errnos(void);
static void check_same_path(void);
static void check_full(void);
static void check_later_path(void);
static void check_slow(void);
static void check_new_path(void);
static void check_gap(void);

/*
 * Runs every check.
 */
int
main(
	void)
{
	/* Nothing is kept at the start. */
	CHECK(volumed_lost_due() == 0U);

	check_decide();
	check_busy_then_free();
	check_errnos();
	check_same_path();
	check_full();
	check_later_path();
	check_slow();
	check_new_path();
	check_gap();

	/* A failed check fails the run. */
	if (failures != 0U) {
		printf("volumed-lost-host-test: FAIL (%u)\n", failures);
		return 1;
	}

	/* Succeeded. */
	printf("volumed-lost-host-test: PASS\n");
	return 0;
}

/* Plays the forced unmount. */
static int
release(
	const char *path)
{
	asked++;
	(void)snprintf(asked_path, sizeof(asked_path), "%s", path);
	return answer;
}

/* Plays a forced unmount that passes for /media/a only. */
static int
release_first(
	const char *path)
{
	int same;

	asked++;
	(void)snprintf(asked_path, sizeof(asked_path), "%s", path);
	same = strcmp(path, "/media/a");
	if (same == 0)
		return 0;

	/* Every other one is in use. */
	return EBUSY;
}

/* Lets every kept path go, so that the next check starts with an empty table. */
static void
empty(void)
{
	answer = 0;
	now += 120000U;
	volumed_lost_retry(now, release);
	CHECK(volumed_lost_due() == 0U);
	asked = 0U;
}

/* What the errno of the first forced unmount means. */
static void
check_decide(void)
{
	/* The mount is gone, or there was none. */
	CHECK(volumed_tidy_decide(0, 0) == VOLUMED_TIDY_DONE);
	CHECK(volumed_tidy_decide(ENOENT, 0) == VOLUMED_TIDY_DONE);
	CHECK(volumed_tidy_decide(ENOTDIR, 0) == VOLUMED_TIDY_DONE);
	CHECK(volumed_tidy_decide(EOPNOTSUPP, 0) == VOLUMED_TIDY_DONE);
	CHECK(volumed_tidy_decide(EINVAL, 0) == VOLUMED_TIDY_DONE);
	CHECK(volumed_tidy_decide(0, 1) == VOLUMED_TIDY_DONE);
	CHECK(volumed_tidy_decide(ENOENT, 1) == VOLUMED_TIDY_DONE);

	/* The volume is still mounted and its medium not closed yet. */
	CHECK(volumed_tidy_decide(EINVAL, 1) == VOLUMED_TIDY_KEEP);

	/* In use, or a failure that passes. */
	CHECK(volumed_tidy_decide(EBUSY, 0) == VOLUMED_TIDY_RETRY);
	CHECK(volumed_tidy_decide(EBUSY, 1) == VOLUMED_TIDY_RETRY);
	CHECK(volumed_tidy_decide(EAGAIN, 0) == VOLUMED_TIDY_RETRY);
	CHECK(volumed_tidy_decide(EINTR, 0) == VOLUMED_TIDY_RETRY);
	CHECK(volumed_tidy_decide(ENOMEM, 0) == VOLUMED_TIDY_RETRY);
	CHECK(volumed_tidy_decide(EIO, 0) == VOLUMED_TIDY_RETRY);
}

/* A mount busy twice and then free is tried three times, not before its time. */
static void
check_busy_then_free(void)
{
	CHECK(volumed_lost_keep("/media/a", now) == 0);
	CHECK(volumed_lost_due() == now + 5000U);

	/* Nothing is tried before the time. */
	volumed_lost_retry(now + 4999U, release);
	CHECK(asked == 0U);

	/* Busy, twice. */
	answer = EBUSY;
	now += 5000U;
	volumed_lost_retry(now, release);
	CHECK(asked == 1U);
	CHECK(strcmp(asked_path, "/media/a") == 0);
	CHECK(volumed_lost_due() == now + 5000U);
	now += 5000U;
	volumed_lost_retry(now, release);
	CHECK(asked == 2U);
	CHECK(volumed_lost_due() == now + 5000U);

	/* Free: the table is empty and nothing wakes. */
	answer = 0;
	now += 5000U;
	volumed_lost_retry(now, release);
	CHECK(asked == 3U);
	CHECK(volumed_lost_due() == 0U);
	volumed_lost_retry(now + 120000U, release);
	CHECK(asked == 3U);
	asked = 0U;
}

/* The errnos that end the tries, and those that do not. */
static void
check_errnos(void)
{
	static const int ends[] = { 0, ENOENT, ENOTDIR, EINVAL, EOPNOTSUPP };
	static const int stays[] = { EBUSY, EAGAIN, EINTR, ENOMEM, EIO };
	unsigned index;

	/* One try with each of these, and the path is gone. */
	for (index = 0U; index < sizeof(ends) / sizeof(ends[0]); index++) {
		CHECK(volumed_lost_keep("/media/a", now) == 0);
		answer = ends[index];
		now += 5000U;
		volumed_lost_retry(now, release);
		CHECK(volumed_lost_due() == 0U);
	}

	/* One try with each of these, and it stays. */
	for (index = 0U; index < sizeof(stays) / sizeof(stays[0]); index++) {
		CHECK(volumed_lost_keep("/media/a", now) == 0);
		answer = stays[index];
		now += 5000U;
		volumed_lost_retry(now, release);
		CHECK(volumed_lost_due() != 0U);
		empty();
	}
	asked = 0U;
}

/* The same path is kept once. */
static void
check_same_path(void)
{
	CHECK(volumed_lost_keep("/media/a", now) == 0);
	CHECK(volumed_lost_keep("/media/a", now) == 0);
	answer = EBUSY;
	now += 5000U;
	volumed_lost_retry(now, release);
	CHECK(asked == 1U);
	empty();
}

/* A full table says so, and keeps what it had. */
static void
check_full(void)
{
	char path[VOLUMED_PATH_MAX];
	unsigned index;

	/* Every place taken. */
	for (index = 0U; index < VOLUMED_VOLUMES_MAX; index++) {
		(void)snprintf(path, sizeof(path), "/media/v%u", index);
		CHECK(volumed_lost_keep(path, now) == 0);
	}

	/* One more does not fit, and a kept one is still known. */
	CHECK(volumed_lost_keep("/media/more", now) == ENOSPC);
	CHECK(volumed_lost_keep("/media/v0", now) == 0);

	/* A round asks each one once. */
	answer = EBUSY;
	now += 5000U;
	volumed_lost_retry(now, release);
	CHECK(asked == VOLUMED_VOLUMES_MAX);
	empty();
}

/* A path added later does not put off the try that is due; some leave and some stay. */
static void
check_later_path(void)
{
	uint64_t due;

	CHECK(volumed_lost_keep("/media/a", now) == 0);
	due = volumed_lost_due();
	CHECK(volumed_lost_keep("/media/b", now + 4000U) == 0);
	CHECK(volumed_lost_due() == due);

	/* Both are asked in one round. */
	answer = EBUSY;
	now = due;
	volumed_lost_retry(now, release);
	CHECK(asked == 2U);
	empty();
}

/* The first twelve tries come five seconds apart, the later ones a minute. */
static void
check_slow(void)
{
	unsigned round;

	CHECK(volumed_lost_keep("/media/a", now) == 0);
	answer = EBUSY;

	/* Tries 1 to 11 leave the next one five seconds away. */
	for (round = 1U; round < 12U; round++) {
		now += 5000U;
		volumed_lost_retry(now, release);
		CHECK(asked == round);
		CHECK(volumed_lost_due() == now + 5000U);
	}

	/* The twelfth leaves it a minute away, and so does every later one. */
	now += 5000U;
	volumed_lost_retry(now, release);
	CHECK(asked == 12U);
	CHECK(volumed_lost_due() == now + 60000U);
	volumed_lost_retry(now + 59999U, release);
	CHECK(asked == 12U);
	now += 60000U;
	volumed_lost_retry(now, release);
	CHECK(asked == 13U);
	CHECK(volumed_lost_due() == now + 60000U);
	empty();

	/* A table that was emptied starts over with the short time. */
	CHECK(volumed_lost_keep("/media/a", now) == 0);
	CHECK(volumed_lost_due() == now + 5000U);
	empty();
}

/* A new path brings the short time back, within five seconds; a kept one does not. */
static void
check_new_path(void)
{
	unsigned round;

	/* The one path, tried until the long time is in use. */
	CHECK(volumed_lost_keep("/media/a", now) == 0);
	answer = EBUSY;
	for (round = 0U; round < 12U; round++) {
		now = volumed_lost_due();
		volumed_lost_retry(now, release);
	}
	CHECK(volumed_lost_due() == now + 60000U);

	/* The same path again changes nothing. */
	CHECK(volumed_lost_keep("/media/a", now + 1000U) == 0);
	CHECK(volumed_lost_due() == now + 60000U);

	/* Another path is tried five seconds after it was added. */
	CHECK(volumed_lost_keep("/media/b", now + 1000U) == 0);
	CHECK(volumed_lost_due() == now + 6000U);

	/* The short tries are counted again from the start. */
	for (round = 0U; round < 11U; round++) {
		now = volumed_lost_due();
		volumed_lost_retry(now, release);
		CHECK(volumed_lost_due() == now + 5000U);
	}

	/* Their twelfth leaves the long time again. */
	now = volumed_lost_due();
	volumed_lost_retry(now, release);
	CHECK(volumed_lost_due() == now + 60000U);
	empty();
}

/* One path leaves from the front, and the other is still asked for by its own name. */
static void
check_gap(void)
{
	CHECK(volumed_lost_keep("/media/a", now) == 0);
	CHECK(volumed_lost_keep("/media/b", now) == 0);
	now += 5000U;
	volumed_lost_retry(now, release_first);
	CHECK(asked == 2U);
	CHECK(strcmp(asked_path, "/media/b") == 0);

	/* Only the second is left. */
	now += 5000U;
	volumed_lost_retry(now, release_first);
	CHECK(asked == 3U);
	CHECK(strcmp(asked_path, "/media/b") == 0);
	CHECK(volumed_lost_due() != 0U);
	empty();
}
