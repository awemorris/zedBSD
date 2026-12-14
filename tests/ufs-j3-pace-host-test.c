/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for the pace of the batched journal's interval commit in
 * src/drivers/fs/ufs-j3-pace.h: fast commits keep the flusher's one second,
 * a slow commit stretches the interval to four times its length, and the
 * interval stops at thirty seconds.
 *
 * cc -std=c99 -O1 -Wall -Wextra -Werror -Isrc/drivers/fs \
 *    -fsanitize=address,undefined -fno-sanitize-recover=all \
 *    tests/ufs-j3-pace-host-test.c -o <out> && <out>
 */

#include <stdint.h>
#include <stdio.h>

#include "ufs-j3-pace.h"

#define MS(n)	((uint64_t)(n) * 1000U)
#define SEC(n)	((uint64_t)(n) * 1000000U)

static int failures;
static int checks;

static void
expect(
	const char *what,
	uint64_t got,
	uint64_t want)
{
	checks++;
	if (got != want) {
		failures++;
		printf("FAIL %s: got %llu, want %llu\n", what, (unsigned long long)got, (unsigned long long)want);
	}
}

int
main(void)
{
	/* Fast commits keep the flusher's second. */
	expect("interval of a 0 us commit", j3_pace_interval_us(0), SEC(1));
	expect("interval of a 1 ms commit", j3_pace_interval_us(MS(1)), SEC(1));
	expect("interval of a 100 ms commit", j3_pace_interval_us(MS(100)), SEC(1));
	expect("interval of a 250 ms commit", j3_pace_interval_us(MS(250)), SEC(1));

	/* Four times the commit once that passes the second. */
	expect("interval of a 300 ms commit", j3_pace_interval_us(MS(300)), MS(1200));
	expect("interval of a 1 s commit", j3_pace_interval_us(SEC(1)), SEC(4));
	expect("interval of a 5 s commit", j3_pace_interval_us(SEC(5)), SEC(20));

	/* The cap: 7.5 s is exactly thirty seconds, anything longer stays there. */
	expect("interval of a 7 s commit", j3_pace_interval_us(SEC(7)), SEC(28));
	expect("interval of a 7.5 s commit", j3_pace_interval_us(MS(7500)), SEC(30));
	expect("interval of a 10 s commit", j3_pace_interval_us(SEC(10)), SEC(30));
	expect("interval of a 1000 s commit", j3_pace_interval_us(SEC(1000)), SEC(30));
	expect("interval of the longest commit", j3_pace_interval_us(UINT64_MAX), SEC(30));

	/* Fast storage is always due: the flusher's period is the pace. */
	expect("fast, nothing elapsed", (uint64_t)j3_pace_due(0, MS(5)), 1);
	expect("fast, a tenth of a second", (uint64_t)j3_pace_due(MS(100), MS(5)), 1);
	expect("fast, a 250 ms commit, nothing elapsed", (uint64_t)j3_pace_due(0, MS(250)), 1);
	expect("fast, a second", (uint64_t)j3_pace_due(SEC(1), MS(5)), 1);

	/* A 5 s commit owes 20 s. */
	expect("5 s commit, 1 s after", (uint64_t)j3_pace_due(SEC(1), SEC(5)), 0);
	expect("5 s commit, 19.999999 s after", (uint64_t)j3_pace_due(SEC(20) - 1U, SEC(5)), 0);
	expect("5 s commit, 20 s after", (uint64_t)j3_pace_due(SEC(20), SEC(5)), 1);
	expect("5 s commit, 25 s after", (uint64_t)j3_pace_due(SEC(25), SEC(5)), 1);

	/* A 10 s commit is capped at 30 s, not 40 s. */
	expect("10 s commit, 29.999999 s after", (uint64_t)j3_pace_due(SEC(30) - 1U, SEC(10)), 0);
	expect("10 s commit, 30 s after", (uint64_t)j3_pace_due(SEC(30), SEC(10)), 1);
	expect("10 s commit, 35 s after", (uint64_t)j3_pace_due(SEC(35), SEC(10)), 1);
	expect("1000 s commit, 30 s after", (uint64_t)j3_pace_due(SEC(30), SEC(1000)), 1);

	/* A commit just past the second waits its 1.2 s, not the second. */
	expect("300 ms commit, 1 s after", (uint64_t)j3_pace_due(SEC(1), MS(300)), 0);
	expect("300 ms commit, 1.2 s after", (uint64_t)j3_pace_due(MS(1200), MS(300)), 1);

	/*
	 * A sync, an fsync, a begin short of room and an allocation short of
	 * blocks never ask this function: only j3_hook() (the interval) does,
	 * and j3_commit() for the others is not reached through it.
	 */
	printf("%d checks, %d failures\n", checks, failures);
	if (failures != 0)
		return 1;
	printf("PASS\n");
	return 0;
}
