/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the clock of the lock screen and the sign-in screen
 * (userland/desktop/wayland/lock-clock.c): on outputs of many sizes, over
 * a card at every height, a clock that is shown is inside the output and
 * never behind the card, a clock is left out only when its smallest size
 * would be, and a card low enough leaves the clock as large as the output
 * asks for.
 *
 * cc -std=c11 -Wall -Wextra -Werror -I. \
 *    tests/wayland-lock-clock-host-test.c \
 *    userland/desktop/wayland/lock-clock.c -o <out> && <out>
 */

#include "userland/desktop/wayland/lock-clock.h"

#include <stdio.h>

/* The top of the smallest clock and its foot: the margin above it, and its two lines. */
#define TEST_MARGIN	24
#define TEST_LEAST_FOOT	104

/* The checks done and failed. */
static unsigned checks;
static unsigned failures;

static void check(int holds, const char *what, int32_t width, int32_t height, int32_t card);

/*
 * Runs the cases and reports the count.
 */
int
main(
	void)
{
	static const int32_t sizes[][2] = { { 512, 300 }, { 800, 480 }, { 960, 600 }, { 600, 960 }, { 1280, 720 }, { 1920, 1080 } };
	struct kwl_lock_clock clock;
	int32_t width;
	int32_t height;
	int32_t card;
	unsigned index;

	/* A card at every height of each output. */
	for (index = 0U; index < sizeof(sizes) / sizeof(sizes[0]); index++) {
		width = sizes[index][0];
		height = sizes[index][1];
		for (card = 0; card <= height; card++) {
			kwl_lock_clock_layout(width, height, card, &clock);

			/* Left out only where the smallest does not fit. */
			if (clock.pixels == 0) {
				check(card < TEST_LEAST_FOOT, "left out with room for it", width, height, card);
				continue;
			}

			/* Shown: clear of the card and of the output's top. */
			check(clock.bottom <= card, "behind the card", width, height, card);
			check(clock.top >= TEST_MARGIN, "out of the output", width, height, card);
		}

		/* No card: a clock. */
		kwl_lock_clock_layout(width, height, height, &clock);
		check(clock.pixels >= 48, "no clock without a card", width, height, height);
	}

	/* A usual screen's size. */
	kwl_lock_clock_layout(1920, 1080, 600, &clock);
	check(clock.pixels == 172, "its size on a usual screen", 1920, 1080, 600);

	/* Reports the tally. */
	printf("wayland-lock-clock-host-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;

	/* Succeeded: every check held. */
	return 0;
}

/* Counts one check, and names it when it does not hold. */
static void
check(
	int holds,
	const char *what,
	int32_t width,
	int32_t height,
	int32_t card)
{
	/* The first few that fail are named. */
	checks++;
	if (holds)
		return;
	failures++;
	if (failures <= 10U)
		printf("FAIL %s: %dx%d, the card at %d\n", what, (int)width, (int)height, (int)card);
}
