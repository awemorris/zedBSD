/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the wait of sessiond's session sweep
 * (userland/desktop/sessiond/sweep-rules.c): the user's processes that
 * exit at once, that exit part-way through, and that ignore SIGTERM and
 * are killed at the limit.  The world is fake: its clock moves only when
 * the sweep pauses, so the elapsed time is exact and the test is fast.
 *
 * cc -std=c99 -O1 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L \
 *    -Iuserland/desktop/sessiond -fsanitize=address,undefined \
 *    -fno-sanitize-recover=all tests/sessiond-sweep-host-test.c \
 *    userland/desktop/sessiond/sweep-rules.c -o <out> && <out>
 */

#include "sweep-rules.h"

#include <signal.h>
#include <stdio.h>
#include <string.h>

/* The most pauses a sweep may make before the test calls it endless. */
#define PAUSES_MAX	1000U

/* The most signals recorded. */
#define SENT_MAX	8U

/* The fake world: when the user's processes exit, and what the sweep did. */
struct world {
	long long clock;
	long long exit_at;	/* the TERM'd processes exit at this time; -1: they ignore TERM */
	int killed;
	int terms;
	int sent[SENT_MAX];
	unsigned sent_count;
	unsigned pauses;
	unsigned probes;
	long long term_at;
};

static unsigned failures;

static void
check(
	int condition,
	const char *what,
	const char *name)
{
	if (!condition) {
		printf("FAIL %s: %s\n", name, what);
		failures++;
	}
}

static void
world_send(
	void *context,
	int signal_number)
{
	struct world *world;

	world = context;
	if (world->sent_count < SENT_MAX)
		world->sent[world->sent_count++] = signal_number;
	if (signal_number == SIGTERM) {
		world->terms++;
		world->term_at = world->clock;
	}
	if (signal_number == SIGKILL)
		world->killed = 1;
}

static int
world_remains(
	void *context)
{
	struct world *world;

	world = context;
	world->probes++;
	if (world->killed)
		return 0;
	if (world->terms == 0)
		return 1;
	if (world->exit_at < 0)
		return 1;
	return world->clock < world->term_at + world->exit_at;
}

static void
world_pause(
	void *context,
	long long milliseconds)
{
	struct world *world;

	world = context;
	world->pauses++;
	world->clock += milliseconds;

	/* An endless sweep stops here so that the test can say so. */
	if (world->pauses > PAUSES_MAX) {
		printf("FAIL the sweep never ends\n");
		failures++;
		world->killed = 1;
	}
}

static long long
world_now(
	void *context)
{
	struct world *world;

	world = context;
	return world->clock;
}

/* Runs one sweep in a fresh world whose processes exit after exit_at (-1: never on TERM). */
static void
run(
	struct world *world,
	long long exit_at)
{
	struct sessiond_sweep_ops ops;

	memset(world, 0, sizeof(*world));
	world->clock = 1000000LL;
	world->exit_at = exit_at;
	ops.send = world_send;
	ops.remains = world_remains;
	ops.pause = world_pause;
	ops.now = world_now;
	sessiond_sweep_run(&ops, world);
}

int
main(void)
{
	struct world world;
	long long elapsed;

	/* They exit at once: one TERM, no pause, no KILL. */
	run(&world, 0);
	elapsed = world.clock - 1000000LL;
	check(world.sent_count == 1U && world.sent[0] == SIGTERM, "only SIGTERM is sent", "at once");
	check(elapsed < SESSIOND_SWEEP_STEP_MS, "no wait of a step", "at once");
	check(world.pauses == 0U, "no pause", "at once");

	/* They exit part-way through: TERM, the wait of about the exit time, no KILL. */
	run(&world, 300);
	elapsed = world.clock - 1000000LL;
	check(world.sent_count == 1U && world.sent[0] == SIGTERM, "only SIGTERM is sent", "part-way");
	check(elapsed >= 300 && elapsed < 300 + SESSIOND_SWEEP_STEP_MS, "elapsed 300 ms to one step more", "part-way");
	check(world.pauses == 6U, "six pauses of a step", "part-way");

	/* They ignore SIGTERM: TERM, the whole limit, then KILL. */
	run(&world, -1);
	elapsed = world.clock - 1000000LL;
	check(world.sent_count == 2U && world.sent[0] == SIGTERM && world.sent[1] == SIGKILL, "SIGTERM then SIGKILL", "ignored");
	check(elapsed >= SESSIOND_SWEEP_LIMIT_MS && elapsed < SESSIOND_SWEEP_LIMIT_MS + SESSIOND_SWEEP_STEP_MS, "elapsed the limit to one step more", "ignored");

	/* They exit exactly as the limit comes: no KILL is needed (the last look is after the last wait). */
	run(&world, SESSIOND_SWEEP_LIMIT_MS);
	check(world.sent_count == 1U && world.sent[0] == SIGTERM, "only SIGTERM at the limit", "at the limit");

	if (failures != 0U) {
		printf("sessiond-sweep: %u failure(s)\n", failures);
		return 1;
	}
	printf("sessiond-sweep: PASS\n");
	return 0;
}
