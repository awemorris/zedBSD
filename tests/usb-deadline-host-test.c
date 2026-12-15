/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the USB deadline list on the host.
 *
 * The expected values below are worked out by hand from the rule in
 * include/drivers/usb/usb-deadline.h: the earliest entry is taken first,
 * an entry expires when its time is not after now, and entries with equal
 * times come out in the order they went in.  They are not taken from the
 * output of the functions.  The random check compares against an
 * insertion-sorted copy of the same entries.
 *
 * Build and run from the top of the tree:
 *   cc -std=c99 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *      -Iinclude tests/usb-deadline-host-test.c -o build/tmp/usb-deadline-host-test
 *   build/tmp/usb-deadline-host-test
 *
 * The last line is "usb-deadline-host-test: PASS".
 */

#include <drivers/usb/usb-deadline.h>

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The entries used by the random check. */
#define MANY 1000

/* The checks run and failed. */
static unsigned checks;
static unsigned failures;

/* Records one check of the table below. */
static void
check(
	const char *name,
	unsigned long got,
	unsigned long want)
{
	checks++;
	if (got == want)
		return;

	failures++;
	printf("FAIL %s: got %lu want %lu\n", name, got, want);
}

/*
 * Walks the list both ways and counts the entries.
 *
 * Every entry must be linked, every prev must be the entry the walk came
 * from, the times must not decrease, and the walk back from the last entry
 * must meet the same entries.  A broken list returns a count that is not
 * the number the caller expects, and a bad link is counted as a failure.
 */
static unsigned
walk(
	const char *name,
	struct drv_usb_deadline *head)
{
	struct drv_usb_deadline *entry;
	struct drv_usb_deadline *last;
	struct drv_usb_deadline *before;
	unsigned count;
	unsigned back;

	count = 0;
	last = NULL;
	before = NULL;
	for (entry = head; entry != NULL; entry = entry->next) {
		check(name, entry->linked != 0, 1);
		check(name, entry->prev == before, 1);
		if (before != NULL)
			check(name, before->when <= entry->when, 1);
		before = entry;
		last = entry;
		count++;
		if (count > MANY + 10U)
			break;
	}

	back = 0;
	for (entry = last; entry != NULL; entry = entry->prev) {
		back++;
		if (back > MANY + 10U)
			break;
	}
	check(name, back, count);

	return count;
}

/*
 * T1: an empty list.
 *
 * Nothing can be taken whatever the time, and the next deadline is none: 0
 * is returned and *when is set to 0 even when it held another value.
 */
static void
test_empty(void)
{
	struct drv_usb_deadline *head;
	uint64_t when;

	head = NULL;
	when = 77;

	check("empty take 0", drv_usb_deadline_take_expired(&head, 0) == NULL, 1);
	check("empty take max",
	    drv_usb_deadline_take_expired(&head, UINT64_MAX) == NULL, 1);
	check("empty next", drv_usb_deadline_next(&head, &when), 0);
	check("empty next when", (unsigned long)when, 0);
}

/*
 * T2: the earliest comes first whatever the order of insertion.
 *
 * Inserted 30, 10, 20 (and again as 20, 30, 10 in a second list); taken at
 * a time past all of them they come out 10, 20, 30, then NULL.
 */
static void
test_order(void)
{
	struct drv_usb_deadline a;
	struct drv_usb_deadline b;
	struct drv_usb_deadline c;
	struct drv_usb_deadline *head;

	memset(&a, 0, sizeof(a));
	memset(&b, 0, sizeof(b));
	memset(&c, 0, sizeof(c));
	head = NULL;

	/* a = 30, b = 10, c = 20. */
	drv_usb_deadline_insert(&head, &a, 30);
	drv_usb_deadline_insert(&head, &b, 10);
	drv_usb_deadline_insert(&head, &c, 20);
	check("order walk", walk("order walk", head), 3);

	check("order 1", drv_usb_deadline_take_expired(&head, 100) == &b, 1);
	check("order 2", drv_usb_deadline_take_expired(&head, 100) == &c, 1);
	check("order 3", drv_usb_deadline_take_expired(&head, 100) == &a, 1);
	check("order 4", drv_usb_deadline_take_expired(&head, 100) == NULL, 1);
	check("order head", head == NULL, 1);

	/* a = 20, b = 30, c = 10, so the order of insertion is the other way. */
	drv_usb_deadline_insert(&head, &a, 20);
	drv_usb_deadline_insert(&head, &b, 30);
	drv_usb_deadline_insert(&head, &c, 10);
	check("order2 1", drv_usb_deadline_take_expired(&head, 100) == &c, 1);
	check("order2 2", drv_usb_deadline_take_expired(&head, 100) == &a, 1);
	check("order2 3", drv_usb_deadline_take_expired(&head, 100) == &b, 1);
	check("order2 4", drv_usb_deadline_take_expired(&head, 100) == NULL, 1);
}

/*
 * T3: an entry whose time is exactly now has expired.
 *
 * One entry at 50: at 49 nothing is taken and the next deadline is 50; at
 * 50 the entry is taken, unlinked, with its time unchanged.  The extremes
 * 0 and UINT64_MAX are taken at the same time as themselves.
 */
static void
test_exact(void)
{
	struct drv_usb_deadline a;
	struct drv_usb_deadline *head;
	uint64_t when;

	memset(&a, 0, sizeof(a));
	head = NULL;
	when = 0;

	drv_usb_deadline_insert(&head, &a, 50);
	check("exact 49", drv_usb_deadline_take_expired(&head, 49) == NULL, 1);
	check("exact next", drv_usb_deadline_next(&head, &when), 1);
	check("exact next when", (unsigned long)when, 50);
	check("exact 50", drv_usb_deadline_take_expired(&head, 50) == &a, 1);
	check("exact linked", a.linked, 0);
	check("exact when kept", (unsigned long)a.when, 50);
	check("exact head", head == NULL, 1);

	drv_usb_deadline_insert(&head, &a, 0);
	check("zero at 0", drv_usb_deadline_take_expired(&head, 0) == &a, 1);

	drv_usb_deadline_insert(&head, &a, UINT64_MAX);
	check("max before", drv_usb_deadline_take_expired(&head, UINT64_MAX - 1) == NULL, 1);
	check("max at", drv_usb_deadline_take_expired(&head, UINT64_MAX) == &a, 1);
}

/*
 * T4: remove.
 *
 * Four entries at 10, 20, 30, 40.  Removing the middle (20), the head (10)
 * and the tail (40) leaves 30, with its links intact after each.  Removing
 * the same entry again, or an entry that was never inserted, changes
 * nothing.
 */
static void
test_remove(void)
{
	struct drv_usb_deadline e[4];
	struct drv_usb_deadline never;
	struct drv_usb_deadline *head;
	unsigned i;

	memset(e, 0, sizeof(e));
	memset(&never, 0, sizeof(never));
	head = NULL;
	for (i = 0; i < 4; i++)
		drv_usb_deadline_insert(&head, &e[i], 10 * (i + 1));
	check("remove walk 4", walk("remove walk 4", head), 4);

	/* The middle. */
	drv_usb_deadline_remove(&head, &e[1]);
	check("remove mid linked", e[1].linked, 0);
	check("remove mid walk", walk("remove mid walk", head), 3);
	check("remove mid link", e[0].next == &e[2], 1);

	/* The same entry again, and one never inserted. */
	drv_usb_deadline_remove(&head, &e[1]);
	drv_usb_deadline_remove(&head, &never);
	check("remove twice walk", walk("remove twice walk", head), 3);
	check("remove twice head", head == &e[0], 1);

	/* The head. */
	drv_usb_deadline_remove(&head, &e[0]);
	check("remove head head", head == &e[2], 1);
	check("remove head walk", walk("remove head walk", head), 2);

	/* The tail. */
	drv_usb_deadline_remove(&head, &e[3]);
	check("remove tail walk", walk("remove tail walk", head), 1);
	check("remove tail next", head->next == NULL, 1);

	/* The last one. */
	drv_usb_deadline_remove(&head, &e[2]);
	check("remove last head", head == NULL, 1);
	drv_usb_deadline_remove(&head, &e[2]);
	check("remove last twice", head == NULL, 1);

	/* A removed entry can be inserted again. */
	drv_usb_deadline_insert(&head, &e[1], 5);
	check("remove reinsert", drv_usb_deadline_take_expired(&head, 5) == &e[1], 1);
}

/*
 * T5: entries with the same time come out in the order they went in.
 *
 * Inserted a, b, c at 10 and d at 5 and e at 10: taken d, a, b, c, e.
 */
static void
test_equal(void)
{
	struct drv_usb_deadline e[5];
	struct drv_usb_deadline *head;

	memset(e, 0, sizeof(e));
	head = NULL;

	drv_usb_deadline_insert(&head, &e[0], 10);
	drv_usb_deadline_insert(&head, &e[1], 10);
	drv_usb_deadline_insert(&head, &e[2], 10);
	drv_usb_deadline_insert(&head, &e[3], 5);
	drv_usb_deadline_insert(&head, &e[4], 10);

	check("equal 1", drv_usb_deadline_take_expired(&head, 10) == &e[3], 1);
	check("equal 2", drv_usb_deadline_take_expired(&head, 10) == &e[0], 1);
	check("equal 3", drv_usb_deadline_take_expired(&head, 10) == &e[1], 1);
	check("equal 4", drv_usb_deadline_take_expired(&head, 10) == &e[2], 1);
	check("equal 5", drv_usb_deadline_take_expired(&head, 10) == &e[4], 1);
	check("equal 6", drv_usb_deadline_take_expired(&head, 10) == NULL, 1);
}

/*
 * T6: only the entries that have expired are taken, and the next deadline
 * is always the earliest of those left.
 *
 * Entries at 30, 10, 20, 40.  next is 30, then 10 after the second insert.
 * At now = 20 the entries 10 and 20 come out and then NULL; next is 30.  An
 * entry inserted earlier than all (5) becomes the next one, and removing it
 * gives 30 again.  A linked entry inserted again moves: 30 becomes 50, so
 * next becomes 40.
 */
static void
test_next(void)
{
	struct drv_usb_deadline e[5];
	struct drv_usb_deadline *head;
	uint64_t when;

	memset(e, 0, sizeof(e));
	head = NULL;
	when = 0;

	drv_usb_deadline_insert(&head, &e[0], 30);
	check("next 1", drv_usb_deadline_next(&head, &when), 1);
	check("next 1 when", (unsigned long)when, 30);

	drv_usb_deadline_insert(&head, &e[1], 10);
	check("next 2", drv_usb_deadline_next(&head, &when), 1);
	check("next 2 when", (unsigned long)when, 10);

	drv_usb_deadline_insert(&head, &e[2], 20);
	drv_usb_deadline_insert(&head, &e[3], 40);
	check("next 3", drv_usb_deadline_next(&head, &when), 1);
	check("next 3 when", (unsigned long)when, 10);

	check("take 10", drv_usb_deadline_take_expired(&head, 20) == &e[1], 1);
	check("take 20", drv_usb_deadline_take_expired(&head, 20) == &e[2], 1);
	check("take stop", drv_usb_deadline_take_expired(&head, 20) == NULL, 1);
	check("next 4", drv_usb_deadline_next(&head, &when), 1);
	check("next 4 when", (unsigned long)when, 30);

	drv_usb_deadline_insert(&head, &e[4], 5);
	check("next 5 when", drv_usb_deadline_next(&head, &when) == 1 && when == 5, 1);
	drv_usb_deadline_remove(&head, &e[4]);
	check("next 6 when", drv_usb_deadline_next(&head, &when) == 1 && when == 30, 1);

	drv_usb_deadline_insert(&head, &e[0], 50);
	check("move walk", walk("move walk", head), 2);
	check("move next", drv_usb_deadline_next(&head, &when) == 1 && when == 40, 1);
	check("move 1", drv_usb_deadline_take_expired(&head, 100) == &e[3], 1);
	check("move 2", drv_usb_deadline_take_expired(&head, 100) == &e[0], 1);
	check("move 3", drv_usb_deadline_take_expired(&head, 100) == NULL, 1);
}

/* The random generator of the next test: a fixed-seed linear congruential one. */
static uint32_t seed = 12345U;

/* Returns the next pseudo-random number in 0..(range - 1). */
static unsigned
random_below(unsigned range)
{
	seed = seed * 1103515245U + 12345U;
	return (unsigned)((seed >> 8) % range);
}

/*
 * T7: 1000 random entries come out in the order of a sort.
 *
 * Times are drawn from 0..299, so many are equal.  The expected order is an
 * insertion sort by (time, insertion number), which is the rule written in
 * the header.  The list is walked for integrity every 100 inserts.  Then
 * about a third of the entries are removed at random, and the rest are
 * taken in steps of the clock and must match the sort of the survivors,
 * with each step taking only entries that have expired.
 */
static void
test_random(void)
{
	static struct drv_usb_deadline e[MANY];
	static unsigned order[MANY];
	static unsigned removed[MANY];
	struct drv_usb_deadline *head;
	struct drv_usb_deadline *got;
	unsigned i;
	unsigned j;
	unsigned count;
	unsigned taken;
	unsigned long now;

	memset(e, 0, sizeof(e));
	memset(removed, 0, sizeof(removed));
	head = NULL;

	for (i = 0; i < MANY; i++) {
		drv_usb_deadline_insert(&head, &e[i], random_below(300));
		if (i % 100 == 99)
			check("random walk", walk("random walk", head), i + 1);
	}

	/* Remove about a third. */
	count = MANY;
	for (i = 0; i < MANY; i++) {
		if (random_below(3) != 0)
			continue;
		drv_usb_deadline_remove(&head, &e[i]);
		removed[i] = 1;
		count--;
	}
	check("random walk after remove", walk("random walk after remove", head), count);

	/* The expected order: the survivors sorted by (time, index). */
	j = 0;
	for (i = 0; i < MANY; i++) {
		unsigned k;

		if (removed[i] != 0)
			continue;

		k = j;
		while (k > 0 &&
		    (e[order[k - 1]].when > e[i].when ||
		    (e[order[k - 1]].when == e[i].when && order[k - 1] > i))) {
			order[k] = order[k - 1];
			k--;
		}
		order[k] = i;
		j++;
	}
	check("random survivors", j, count);

	/* Take them as the clock moves from 0 to 299 in steps of 7. */
	taken = 0;
	for (now = 0; now < 306; now += 7) {
		while (1) {
			got = drv_usb_deadline_take_expired(&head, now);
			if (got == NULL)
				break;
			check("random not early", got->when <= now, 1);
			check("random unlinked", got->linked, 0);
			if (taken < count)
				check("random order", got == &e[order[taken]], 1);
			taken++;

			/* A list that never empties must not hang the test. */
			if (taken > MANY)
				break;
		}

		/* What is left has not expired. */
		if (head != NULL)
			check("random left", head->when > now, 1);
	}
	check("random taken", taken, count);
	check("random empty", head == NULL, 1);
}

/* One row of the verdict table. */
struct verdict_row {
	const char *name;
	int error;
	unsigned armed;
	unsigned terminal;
	unsigned pending;
	unsigned rearms;
	enum drv_usb_deadline_verdict want;
};

/* The rows, worked out by hand from the rules R1 to R8 in the design. */
static const struct verdict_row verdict_rows[] = {
	{ "R1 armed 0", EBUSY, 0, 0, 1, 0, DRV_USB_DEADLINE_DROP },
	{ "R2 terminal claimed", EBUSY, 1, 1, 1, 0, DRV_USB_DEADLINE_DROP },
	{ "R3 cancelled", 0, 1, 0, 1, 0, DRV_USB_DEADLINE_DROP },
	{ "R4 already", EALREADY, 1, 0, 1, 0, DRV_USB_DEADLINE_DROP },
	{ "R5 nodev", ENODEV, 1, 0, 1, 0, DRV_USB_DEADLINE_DROP },
	{ "R6 again", EAGAIN, 1, 0, 0, 0, DRV_USB_DEADLINE_REARM },
	{ "R6 again last", EAGAIN, 1, 0, 1, 49, DRV_USB_DEADLINE_REARM },
	{ "R6 again limit", EAGAIN, 1, 0, 1, 50, DRV_USB_DEADLINE_REPORT },
	{ "R6 busy", EBUSY, 1, 0, 1, 0, DRV_USB_DEADLINE_REARM },
	{ "R6 busy limit", EBUSY, 1, 0, 1, 50, DRV_USB_DEADLINE_REPORT },
	{ "R7 inval not pending", EINVAL, 1, 0, 0, 0, DRV_USB_DEADLINE_DROP },
	{ "R8 inval pending", EINVAL, 1, 0, 1, 0, DRV_USB_DEADLINE_REPORT },
	{ "R8 io", EIO, 1, 0, 1, 0, DRV_USB_DEADLINE_REPORT },
	{ "R8 timedout", ETIMEDOUT, 1, 0, 1, 0, DRV_USB_DEADLINE_REPORT },
	{ "R8 nomem", ENOMEM, 1, 0, 1, 0, DRV_USB_DEADLINE_REPORT },
	{ "R1 before R8", EIO, 0, 0, 1, 0, DRV_USB_DEADLINE_DROP },
	{ "R2 before R8", EIO, 1, 1, 1, 0, DRV_USB_DEADLINE_DROP }
};

/* Runs the hand-written rows. */
static void
test_verdict_rows(void)
{
	unsigned i;

	for (i = 0; i < sizeof(verdict_rows) / sizeof(verdict_rows[0]); i++) {
		const struct verdict_row *r;

		r = &verdict_rows[i];
		check(r->name, drv_usb_deadline_judge(r->error, r->armed,
		    r->terminal, r->pending, r->rearms), r->want);
	}
}

/*
 * The expected verdict, worked out another way than the header does it:
 * first by the kind of error, then by the flags.
 */
static enum drv_usb_deadline_verdict
verdict_reference(
	int error,
	unsigned armed,
	unsigned terminal,
	unsigned pending,
	unsigned rearms)
{
	/* A transfer that already lost its deadline or its end needs nothing. */
	if (armed == 0 || terminal != 0)
		return DRV_USB_DEADLINE_DROP;

	switch (error) {
	case 0:
	case EALREADY:
	case ENODEV:
		return DRV_USB_DEADLINE_DROP;
	case EAGAIN:
	case EBUSY:
		return rearms < 50 ? DRV_USB_DEADLINE_REARM :
		    DRV_USB_DEADLINE_REPORT;
	case EINVAL:
		return pending == 0 ? DRV_USB_DEADLINE_DROP :
		    DRV_USB_DEADLINE_REPORT;
	default:
		return DRV_USB_DEADLINE_REPORT;
	}
}

/* Runs every combination of the inputs against the reference. */
static void
test_verdict_all(void)
{
	static const int errors[] = {
		0, EALREADY, ENODEV, EAGAIN, EBUSY, EINVAL, EIO, ETIMEDOUT,
		ENOMEM, EPIPE
	};
	static const unsigned rearm_counts[] = { 0, 1, 49, 50, 51, UINT_MAX };
	unsigned e, a, t, p, r;
	unsigned seen;

	seen = 0;
	for (e = 0; e < sizeof(errors) / sizeof(errors[0]); e++)
		for (a = 0; a < 2; a++)
			for (t = 0; t < 2; t++)
				for (p = 0; p < 2; p++)
					for (r = 0; r < sizeof(rearm_counts) /
					    sizeof(rearm_counts[0]); r++) {
						check("verdict all",
						    drv_usb_deadline_judge(errors[e], a, t, p,
						    rearm_counts[r]),
						    verdict_reference(errors[e], a, t, p,
						    rearm_counts[r]));
						seen++;
					}
	check("verdict all count", seen, 480);
}

int
main(void)
{
	test_empty();
	test_order();
	test_exact();
	test_remove();
	test_equal();
	test_next();
	test_random();
	test_verdict_rows();
	test_verdict_all();

	printf("usb-deadline-host-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0) {
		printf("usb-deadline-host-test: FAIL\n");
		return 1;
	}

	printf("usb-deadline-host-test: PASS\n");
	return 0;
}
