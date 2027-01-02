/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the waits of sessiond's session sweep
 * (userland/desktop/sessiond/sweep-rules.c): the user's processes that
 * exit at once, that exit part-way through, that ignore SIGTERM and are
 * killed at the limit, that take a while to go after SIGKILL or never go,
 * and a sweep that kills at once; and the wait for a session told to end.
 * The world is fake: its clock moves only when the sweep pauses, so the
 * elapsed time is exact and the test is fast.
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
	long long die_after;	/* the killed processes are gone this long after SIGKILL; -1: they never go */
	int killed;
	int terms;
	unsigned kills;
	int sent[SENT_MAX];
	unsigned sent_count;
	unsigned pauses;
	unsigned probes;
	long long term_at;
	long long kill_at;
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
	if (signal_number == SIGKILL) {
		if (!world->killed)
			world->kill_at = world->clock;
		world->killed = 1;
		world->kills++;
	}
}

static int
world_remains(
	void *context)
{
	struct world *world;

	world = context;
	world->probes++;
	if (world->killed) {
		if (world->die_after < 0)
			return 1;
		return world->clock < world->kill_at + world->die_after;
	}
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
		world->die_after = 0;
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

/*
 * Runs one sweep in a fresh world whose processes exit after exit_at (-1:
 * never on TERM) and go die_after after SIGKILL (-1: never).  Returns what
 * the sweep reports.
 */
static int
run(
	struct world *world,
	long long exit_at,
	long long die_after,
	long long ask_ms)
{
	struct sessiond_sweep_ops ops;

	memset(world, 0, sizeof(*world));
	world->clock = 1000000LL;
	world->exit_at = exit_at;
	world->die_after = die_after;
	ops.send = world_send;
	ops.remains = world_remains;
	ops.pause = world_pause;
	ops.now = world_now;
	return sessiond_sweep_run(&ops, world, ask_ms);
}

/* One step of the wait for a session told to end, at a time, and what is expected of it. */
static void
leave_at(
	struct sessiond_leave *leave,
	long long now_ms,
	enum sessiond_leave_step expected,
	const char *what)
{
	enum sessiond_leave_step step;

	step = sessiond_leave_step(leave, now_ms);
	check(step == expected, what, "leave");
}

int
main(void)
{
	struct world world;
	struct sessiond_leave leave;
	long long elapsed;
	int gone;

	/* They exit at once: one TERM, no pause, no KILL. */
	gone = run(&world, 0, 0, SESSIOND_SWEEP_LIMIT_MS);
	check(gone == 1, "reported gone", "at once");
	elapsed = world.clock - 1000000LL;
	check(world.sent_count == 1U && world.sent[0] == SIGTERM, "only SIGTERM is sent", "at once");
	check(elapsed < SESSIOND_SWEEP_STEP_MS, "no wait of a step", "at once");
	check(world.pauses == 0U, "no pause", "at once");

	/* They exit part-way through: TERM, the wait of about the exit time, no KILL. */
	gone = run(&world, 300, 0, SESSIOND_SWEEP_LIMIT_MS);
	check(gone == 1, "reported gone", "part-way");
	elapsed = world.clock - 1000000LL;
	check(world.sent_count == 1U && world.sent[0] == SIGTERM, "only SIGTERM is sent", "part-way");
	check(elapsed >= 300 && elapsed < 300 + SESSIOND_SWEEP_STEP_MS, "elapsed 300 ms to one step more", "part-way");
	check(world.pauses == 6U, "six pauses of a step", "part-way");

	/* They ignore SIGTERM: TERM, the whole limit, then KILL. */
	gone = run(&world, -1, 0, SESSIOND_SWEEP_LIMIT_MS);
	check(gone == 1, "reported gone", "ignored");
	elapsed = world.clock - 1000000LL;
	check(world.sent_count == 2U && world.sent[0] == SIGTERM && world.sent[1] == SIGKILL, "SIGTERM then SIGKILL", "ignored");
	check(elapsed >= SESSIOND_SWEEP_LIMIT_MS && elapsed < SESSIOND_SWEEP_LIMIT_MS + SESSIOND_SWEEP_STEP_MS, "elapsed the limit to one step more", "ignored");

	/* They exit exactly as the limit comes: no KILL is needed (the last look is after the last wait). */
	gone = run(&world, SESSIOND_SWEEP_LIMIT_MS, 0, SESSIOND_SWEEP_LIMIT_MS);
	check(gone == 1, "reported gone", "at the limit");
	check(world.sent_count == 1U && world.sent[0] == SIGTERM, "only SIGTERM at the limit", "at the limit");

	/* They go 200 ms after SIGKILL: reported gone, after the limit and that. */
	gone = run(&world, -1, 200, SESSIOND_SWEEP_LIMIT_MS);
	elapsed = world.clock - 1000000LL;
	check(gone == 1, "reported gone", "slow to die");
	check(elapsed == 2200, "2.2 seconds in all", "slow to die");

	/* They never go: reported left after both limits, with SIGKILL sent again. */
	gone = run(&world, -1, -1, SESSIOND_SWEEP_LIMIT_MS);
	elapsed = world.clock - 1000000LL;
	check(gone == 0, "reported left", "never");
	check(elapsed == SESSIOND_SWEEP_LIMIT_MS + SESSIOND_SWEEP_KILL_MS, "5 seconds in all", "never");
	check(world.terms == 1 && world.kills >= 2U, "one SIGTERM, SIGKILL again", "never");

	/* Killing at once: no SIGTERM, and only the kill's limit. */
	gone = run(&world, -1, -1, 0);
	elapsed = world.clock - 1000000LL;
	check(gone == 0, "reported left", "kill now");
	check(world.terms == 0, "no SIGTERM", "kill now");
	check(elapsed == SESSIOND_SWEEP_KILL_MS, "the kill's limit", "kill now");
	gone = run(&world, -1, 0, 0);
	check(gone == 1 && world.terms == 0 && world.kills == 1U, "one SIGKILL", "kill now, gone");

	/* A shorter time to end, as while the machine stops: one that ends in it is not killed. */
	gone = run(&world, 300, 0, 700);
	elapsed = world.clock - 1000000LL;
	check(gone == 1, "reported gone", "short time");
	check(world.sent_count == 1U && world.sent[0] == SIGTERM, "only SIGTERM is sent", "short time");
	check(elapsed == 300, "goes on as soon as none is left", "short time");

	/* One that does not is killed when that time is over, within a second in all. */
	gone = run(&world, -1, 50, 700);
	elapsed = world.clock - 1000000LL;
	check(gone == 1, "reported gone", "short time, ignored");
	check(world.sent_count >= 2U && world.sent[0] == SIGTERM && world.sent[1] == SIGKILL, "SIGTERM then SIGKILL", "short time, ignored");
	check(world.kill_at - 1000000LL == 700, "SIGKILL after 700 ms", "short time, ignored");
	check(elapsed < 1000, "less than a second in all", "short time, ignored");

	/* The wait for a session told to end. */
	memset(&leave, 0, sizeof(leave));
	leave_at(&leave, 5000000LL, SESSIOND_LEAVE_WAIT, "not told: waits");
	sessiond_leave_ask(&leave, 100000LL);
	sessiond_leave_ask(&leave, 104000LL);
	leave_at(&leave, 100000LL + 19999LL, SESSIOND_LEAVE_WAIT, "19999 ms: waits");
	leave_at(&leave, 100000LL + 20000LL, SESSIOND_LEAVE_KILL, "20000 ms: kill");
	leave_at(&leave, 100000LL + 20001LL, SESSIOND_LEAVE_WAIT, "kill only once");
	leave_at(&leave, 120000LL + 2999LL, SESSIOND_LEAVE_WAIT, "2999 ms after the kill: waits");
	leave_at(&leave, 120000LL + 3000LL, SESSIOND_LEAVE_GIVE_UP, "3000 ms after the kill: gives up");

	if (failures != 0U) {
		printf("sessiond-sweep: %u failure(s)\n", failures);
		return 1;
	}
	printf("sessiond-sweep: PASS\n");
	return 0;
}
