/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Music's queue (userland/desktop/music/order.c): going through a list,
 * repeating, shuffle on and off, and following a collection read again.
 * The mixing is checked with fixed seeds.
 */

#include "userland/desktop/music/music.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

static unsigned checks;
static unsigned failures;

static void check(int good, const char *what);
static void expect(struct mu_order *order, int step, int by_user, long wanted, const char *what);
static int once_each(const struct mu_order *order, const size_t *list, size_t count);
static void test_list(void);
static void test_repeat(void);
static void test_shuffle(void);
static void test_small(void);
static void test_renumber(void);

/* The list the tests queue. */
static const size_t list[5] = { 10U, 11U, 12U, 13U, 14U };

/* A longer one, so that a mix differs from the list. */
static size_t many[40];

int
main(void)
{
	size_t index;

	/* The longer list. */
	for (index = 0U; index < 40U; index++)
		many[index] = 100U + index;

	test_list();
	test_repeat();
	test_shuffle();
	test_small();
	test_renumber();

	/* The outcome. */
	if (failures != 0U) {
		printf("music-order-host-test: FAIL (%u of %u checks)\n", failures, checks);
		return 1;
	}
	printf("music-order-host-test: PASS (%u checks)\n", checks);
	return 0;
}

/* Counts a check, and says one that fails. */
static void
check(
	int good,
	const char *what)
{
	checks++;
	if (good)
		return;
	failures++;
	printf("FAIL: %s\n", what);
}

/* A step gives a song, or with wanted -1 finds nothing there. */
static void
expect(
	struct mu_order *order,
	int step,
	int by_user,
	long wanted,
	const char *what)
{
	size_t song;
	int error;

	song = 0U;
	error = mu_order_step(order, step, by_user, &song);
	if (wanted < 0) {
		check(error == ENOENT, what);
		return;
	}
	check(error == 0 && song == (size_t)wanted, what);
}

/* Whether the playing order holds each song of the list once. */
static int
once_each(
	const struct mu_order *order,
	const size_t *songs,
	size_t count)
{
	size_t index;
	size_t place;
	unsigned found;

	if (order->count != count)
		return 0;
	for (index = 0U; index < count; index++) {
		found = 0U;
		for (place = 0U; place < count; place++) {
			if (order->songs[place] == songs[index])
				found++;
		}
		if (found != 1U)
			return 0;
	}
	return 1;
}

/* A list played through, and back. */
static void
test_list(void)
{
	struct mu_order order;

	memset(&order, 0, sizeof(order));
	check(mu_order_set(&order, list, 5U, 10U) == 0, "a queue is made");
	expect(&order, 1, 0, 11, "a song's end goes on to the next");
	expect(&order, 1, 1, 12, "Next goes on");
	expect(&order, -1, 1, 11, "Previous goes back");
	expect(&order, 2, 1, 13, "two presses of Next at once");
	expect(&order, 1, 0, 14, "to the last");
	expect(&order, 1, 0, -1, "past the last, nothing (repeat off)");
	expect(&order, 1, 1, -1, "Next past the last, nothing (repeat off)");
	check(mu_order_set(&order, list, 5U, 12U) == 0, "a queue from the middle");
	expect(&order, 1, 0, 13, "it starts at the song chosen");
	check(mu_order_set(&order, list, 5U, 10U) == 0, "a queue from the first");
	expect(&order, -1, 1, -1, "Previous at the first, nothing");
	expect(&order, 1, 1, 11, "the place stays at the first");
	check(mu_order_set(&order, list, 5U, 99U) == 0, "a song the list does not have");
	check(order.count == 1U && order.songs[0] == 99U, "is a queue of its own");
	mu_order_release(&order);
	expect(&order, 1, 1, -1, "an empty queue gives nothing");
}

/* Repeating all and one. */
static void
test_repeat(void)
{
	struct mu_order order;

	memset(&order, 0, sizeof(order));
	order.repeat = MU_REPEAT_ALL;
	check(mu_order_set(&order, list, 5U, 14U) == 0, "a queue at the last");
	expect(&order, 1, 0, 10, "repeat all: the end goes to the start");
	check(mu_order_set(&order, list, 5U, 14U) == 0, "again at the last");
	expect(&order, 1, 1, 10, "repeat all: Next goes to the start");
	check(mu_order_set(&order, list, 5U, 10U) == 0, "at the first");
	expect(&order, -1, 1, -1, "repeat all: Previous at the first stays");

	order.repeat = MU_REPEAT_ONE;
	check(mu_order_set(&order, list, 5U, 11U) == 0, "a queue for repeat one");
	expect(&order, 1, 0, 11, "repeat one: the song's end plays it again");
	expect(&order, 1, 0, 11, "and again");
	expect(&order, 1, 1, 12, "repeat one: Next still goes on");
	expect(&order, -1, 1, 11, "repeat one: Previous goes back");
	check(mu_order_set(&order, list, 5U, 14U) == 0, "repeat one at the last");
	expect(&order, 1, 0, 14, "repeat one: the last plays again");
	expect(&order, 1, 1, -1, "repeat one: Next past the last, nothing");
	mu_order_release(&order);
}

/* Mixing and putting back. */
static void
test_shuffle(void)
{
	struct mu_order order;
	size_t song;
	size_t last;
	size_t index;
	uint32_t seed;
	int good;

	memset(&order, 0, sizeof(order));
	order.seed = 12345U;
	check(mu_order_set(&order, many, 40U, 107U) == 0, "a long queue");
	mu_order_shuffle(&order, 1);
	check(order.at == 0U && order.songs[0] == 107U, "shuffle keeps the song playing first");
	check(once_each(&order, many, 40U), "shuffle keeps every song once");
	check(memcmp(order.songs + 1, many, 7U * sizeof(many[0])) != 0, "shuffle mixes the others");
	expect(&order, 0, 1, 107, "the song playing stays");
	expect(&order, 1, 1, (long)order.songs[1], "Next goes through the mix");
	song = order.songs[order.at];
	mu_order_shuffle(&order, 0);
	check(memcmp(order.songs, many, sizeof(many)) == 0, "shuffle off: the list's order again");
	check(order.songs[order.at] == song, "at the song playing");
	expect(&order, 1, 0, (long)song + 1, "and goes on from there");

	/* A queue made while shuffle is on starts at its song. */
	mu_order_shuffle(&order, 1);
	check(mu_order_set(&order, many, 40U, 120U) == 0, "a queue made with shuffle on");
	check(order.at == 0U && order.songs[0] == 120U && once_each(&order, many, 40U), "starts at its song, every song once");

	/* The wrap mixes anew, and the song just played does not come first. */
	good = 1;
	order.repeat = MU_REPEAT_ALL;
	for (seed = 1U; seed <= 300U; seed++) {
		order.seed = seed;
		check(mu_order_set(&order, list, 3U, 10U) == 0, "a short shuffled queue");
		for (index = 1U; index < 3U; index++)
			(void)mu_order_step(&order, 1, 0, &song);
		last = order.songs[order.at];
		(void)mu_order_step(&order, 1, 0, &song);
		if (song == last || order.at != 0U || !once_each(&order, list, 3U))
			good = 0;
	}
	check(good, "repeat all with shuffle: mixed anew, the last song not first, every song once");
	mu_order_release(&order);
}

/* A queue of one song, or none. */
static void
test_small(void)
{
	struct mu_order order;

	memset(&order, 0, sizeof(order));
	order.seed = 7U;
	mu_order_shuffle(&order, 1);
	check(order.count == 0U && order.shuffle == 1, "shuffle on an empty queue changes nothing but the switch");
	check(mu_order_set(&order, list, 1U, 10U) == 0, "a queue of one");
	mu_order_shuffle(&order, 0);
	mu_order_shuffle(&order, 1);
	check(order.count == 1U && order.songs[0] == 10U && order.at == 0U, "shuffle leaves one song");
	expect(&order, 1, 0, -1, "one song, repeat off, ends");
	order.repeat = MU_REPEAT_ALL;
	expect(&order, 1, 0, 10, "one song, repeat all, again");
	order.repeat = MU_REPEAT_ONE;
	expect(&order, 1, 0, 10, "one song, repeat one, again");
	mu_order_release(&order);
}

/* A collection read again. */
static void
test_renumber(void)
{
	struct mu_order order;
	size_t map[15];
	size_t index;

	memset(&order, 0, sizeof(order));
	for (index = 0U; index < 15U; index++)
		map[index] = index;

	/* A song before the one playing goes; the others get new indexes. */
	check(mu_order_set(&order, list, 5U, 12U) == 0, "a queue");
	map[10] = MU_ORDER_GONE;
	map[11] = 0U;
	map[12] = 1U;
	map[13] = 2U;
	map[14] = 3U;
	mu_order_renumber(&order, map, 15U);
	check(order.count == 4U && order.songs[order.at] == 1U, "the song playing is kept at its new index");
	expect(&order, 1, 0, 2, "and the next follows");
	expect(&order, -2, 1, 0, "and the one before");

	/* The song playing goes: the queue is at the one after it. */
	check(mu_order_set(&order, list, 5U, 12U) == 0, "a queue again");
	for (index = 0U; index < 15U; index++)
		map[index] = index;
	map[12] = MU_ORDER_GONE;
	mu_order_renumber(&order, map, 15U);
	expect(&order, 0, 1, 13, "the song gone: the one after it");
	expect(&order, -1, 1, 11, "the one before it");

	/* The last one, playing, goes. */
	check(mu_order_set(&order, list, 5U, 14U) == 0, "a queue at the last");
	for (index = 0U; index < 15U; index++)
		map[index] = index;
	map[14] = MU_ORDER_GONE;
	mu_order_renumber(&order, map, 15U);
	expect(&order, 0, 1, -1, "the last gone, repeat off: nothing");
	order.repeat = MU_REPEAT_ALL;
	expect(&order, 0, 1, 10, "the last gone, repeat all: the start");
	order.repeat = MU_REPEAT_OFF;

	/* An index past the map is gone; shuffle off after a rescan keeps the list's order. */
	order.seed = 99U;
	check(mu_order_set(&order, list, 5U, 11U) == 0, "a queue to shuffle");
	mu_order_shuffle(&order, 1);
	for (index = 0U; index < 15U; index++)
		map[index] = index;
	mu_order_renumber(&order, map, 14U);
	check(order.count == 4U && order.songs[order.at] == 11U, "an index past the map is gone");
	mu_order_shuffle(&order, 0);
	check(order.count == 4U && order.songs[0] == 10U && order.songs[1] == 11U && order.songs[2] == 12U && order.songs[3] == 13U && order.at == 1U,
	    "shuffle off after a rescan: the list's order at the song");
	mu_order_release(&order);
}
