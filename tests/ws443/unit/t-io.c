/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A test of the bounded polling helpers and the cancellable sleep.
 *
 * The test drives them with a table of its own: a virtual clock that only
 * moves when a wait is requested (or, in one case, when the clock is read), a
 * register that matches from a chosen time on, and counters for every read
 * and every wait.  A sleep can be rounded up to a tick, as the kernel's sleep
 * is, which is what makes a deadline easy to step over.
 *
 * The expected counts are worked out by hand from the rules: a poll reads,
 * then looks at the clock, then waits one step; after the deadline it reads
 * once more before it gives up.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <uapi/errno.h>

#include "ace-io.h"
#include "check.h"
#include "fake-kern.h"

#define SIM_WAITS_MAX 512U

struct sim {
	uint64_t now;
	/* The register matches from this time on; ~0 means never. */
	uint64_t ready_at;
	/* A sleep is rounded up to a multiple of this many microseconds. */
	uint64_t tick;
	/* Every call of now_us moves the clock on by this much afterwards. */
	uint64_t now_step;
	/* When script_len is not 0 the clock reads these values in turn. */
	uint64_t script[8];
	unsigned script_len;
	unsigned script_pos;
	unsigned reads8;
	unsigned reads16;
	unsigned reads32;
	unsigned spins;
	unsigned sleeps;
	unsigned spin_arg[SIM_WAITS_MAX];
	unsigned sleep_arg[SIM_WAITS_MAX];
};

#define NEVER (~(uint64_t)0)

static void
sim_init(
	struct sim *sim)
{
	memset(sim, 0, sizeof(*sim));
	sim->ready_at = NEVER;
	sim->tick = 1;
}

static uint8_t
sim_read8(
	void *context,
	uint32_t offset)
{
	struct sim *sim = context;

	(void)offset;
	sim->reads8++;
	if (sim->now >= sim->ready_at)
		return 0xF5U;
	return 0x00U;
}

static uint16_t
sim_read16(
	void *context,
	uint32_t offset)
{
	struct sim *sim = context;

	(void)offset;
	sim->reads16++;
	if (sim->now >= sim->ready_at)
		return 0xBEEFU;
	return 0x0000U;
}

static uint32_t
sim_read32(
	void *context,
	uint32_t offset)
{
	struct sim *sim = context;

	(void)offset;
	sim->reads32++;
	if (sim->now >= sim->ready_at)
		return 0xDEADBEEFU;
	return 0x00000000U;
}

static void
sim_spin(
	void *context,
	unsigned microseconds)
{
	struct sim *sim = context;

	CHECK(microseconds <= ACE_IO_SPIN_MAX_US);
	CHECK(microseconds != 0);
	if (sim->spins < SIM_WAITS_MAX)
		sim->spin_arg[sim->spins] = microseconds;
	sim->spins++;

	/* A zero wait still moves the clock, so a bad caller cannot hang. */
	sim->now += microseconds;
	if (microseconds == 0)
		sim->now += 1;
}

static void
sim_sleep(
	void *context,
	unsigned microseconds)
{
	struct sim *sim = context;
	uint64_t rounded;

	rounded = ((uint64_t)microseconds + sim->tick - 1U) / sim->tick *
		  sim->tick;
	if (sim->sleeps < SIM_WAITS_MAX)
		sim->sleep_arg[sim->sleeps] = microseconds;
	sim->sleeps++;
	sim->now += rounded;
}

static uint64_t
sim_now(
	void *context)
{
	struct sim *sim = context;
	uint64_t now;

	if (sim->script_len != 0) {
		if (sim->script_pos < sim->script_len)
			return sim->script[sim->script_pos++];
		return sim->script[sim->script_len - 1U];
	}
	now = sim->now;
	sim->now += sim->now_step;
	return now;
}

static void
sim_io(
	struct sim *sim,
	struct drv_ace_io *io)
{
	memset(io, 0, sizeof(*io));
	io->context = sim;
	io->read8 = sim_read8;
	io->read16 = sim_read16;
	io->read32 = sim_read32;
	io->spin_us = sim_spin;
	io->sleep_us = sim_sleep;
	io->now_us = sim_now;
}

static void
test_poll_widths(void)
{
	struct sim sim;
	struct drv_ace_io io;
	int error;

	/* Each width reads only through the callback of its own width. */
	sim_init(&sim);
	sim_io(&sim, &io);
	sim.ready_at = 0;
	error = ace_io_poll8(&io, 0x83, 0x0F, 0x05, 10, 100);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(sim.reads8, 1);
	CHECK_EQ_U32(sim.reads16, 0);
	CHECK_EQ_U32(sim.reads32, 0);
	error = ace_io_poll16(&io, 0x0E, 0xFF00, 0xBE00, 10, 100);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(sim.reads8, 1);
	CHECK_EQ_U32(sim.reads16, 1);
	CHECK_EQ_U32(sim.reads32, 0);
	error = ace_io_poll32(&io, 0x08, 0xFFFF0000U, 0xDEAD0000U, 10, 100);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(sim.reads32, 1);
	CHECK_EQ_U32(sim.spins, 0);
	CHECK_EQ_U32(sim.sleeps, 0);

	/* A masked value that does not match times out. */
	sim_init(&sim);
	sim_io(&sim, &io);
	sim.ready_at = 0;
	error = ace_io_poll8(&io, 0x83, 0xF0, 0x50, 10, 50);
	CHECK_EQ_INT(error, ETIMEDOUT);
}

static void
test_poll_steps(void)
{
	struct sim sim;
	struct drv_ace_io io;
	int error;

	/*
	 * The interval 10 is below the busy limit, so every wait is a busy
	 * wait of 10.  The register is ready at 35, so the reads are at 0, 10,
	 * 20, 30 and 40, and the fifth one matches: five reads, four waits.
	 */
	sim_init(&sim);
	sim_io(&sim, &io);
	sim.ready_at = 35;
	error = ace_io_poll32(&io, 0x08, 0x1, 0x1, 10, 1000);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(sim.reads32, 5);
	CHECK_EQ_U32(sim.spins, 4);
	CHECK_EQ_U32(sim.sleeps, 0);
	CHECK_EQ_U32(sim.spin_arg[0], 10);
	CHECK_EQ_U32(sim.now, 40);

	/*
	 * The interval 49 is the longest busy one, the interval 50 the
	 * shortest sleeping one.
	 */
	sim_init(&sim);
	sim_io(&sim, &io);
	sim.ready_at = 1;
	error = ace_io_poll32(&io, 0x08, 0x1, 0x1, 49, 1000);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(sim.spins, 1);
	CHECK_EQ_U32(sim.sleeps, 0);
	sim_init(&sim);
	sim_io(&sim, &io);
	sim.ready_at = 1;
	error = ace_io_poll32(&io, 0x08, 0x1, 0x1, 50, 1000);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(sim.spins, 0);
	CHECK_EQ_U32(sim.sleeps, 1);
	CHECK_EQ_U32(sim.sleep_arg[0], 50);

	/*
	 * The interval 100 sleeps, and the sleep is rounded up to a tick of
	 * 1000.  The register is ready at 500: the read at 0 fails, the sleep
	 * ends at 1000, and the read there matches.
	 */
	sim_init(&sim);
	sim_io(&sim, &io);
	sim.tick = 1000;
	sim.ready_at = 500;
	error = ace_io_poll32(&io, 0x08, 0x1, 0x1, 100, 10000);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(sim.reads32, 2);
	CHECK_EQ_U32(sim.sleeps, 1);
	CHECK_EQ_U32(sim.sleep_arg[0], 100);
	CHECK_EQ_U32(sim.now, 1000);
}

static void
test_poll_timeout(void)
{
	struct sim sim;
	struct drv_ace_io io;
	int error;

	/*
	 * Never ready, interval 100, tick 1000, timeout 2500.  The reads are at
	 * 0, 1000, 2000 and 3000; at 3000 the deadline has passed, so one more
	 * read follows and then the timeout: five reads.
	 */
	sim_init(&sim);
	sim_io(&sim, &io);
	sim.tick = 1000;
	error = ace_io_poll32(&io, 0x08, 0x1, 0x1, 100, 2500);
	CHECK_EQ_INT(error, ETIMEDOUT);
	CHECK_EQ_U32(sim.reads32, 5);
	CHECK_EQ_U32(sim.sleeps, 3);
	CHECK_EQ_U32(sim.now, 3000);

	/*
	 * A timeout of 0 reads, sees the deadline has passed, reads once more
	 * and gives up: two reads and no wait.
	 */
	sim_init(&sim);
	sim_io(&sim, &io);
	error = ace_io_poll8(&io, 0x83, 0xFF, 0xF5, 10, 0);
	CHECK_EQ_INT(error, ETIMEDOUT);
	CHECK_EQ_U32(sim.reads8, 2);
	CHECK_EQ_U32(sim.spins, 0);
	CHECK_EQ_U32(sim.sleeps, 0);

	/*
	 * A register that matches only when the deadline has already passed
	 * is still seen: the clock moves on by 700 after each reading, the
	 * register is ready at 1000 and the timeout is 500.  The first read is
	 * at 700 and fails, the clock read then reports 700, which is past the
	 * deadline, and the extra read at 1400 matches.
	 */
	sim_init(&sim);
	sim_io(&sim, &io);
	sim.now_step = 700;
	sim.ready_at = 1000;
	error = ace_io_poll32(&io, 0x08, 0x1, 0x1, 100, 500);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(sim.reads32, 2);
	CHECK_EQ_U32(sim.spins, 0);
	CHECK_EQ_U32(sim.sleeps, 0);

	/* The same on every width. */
	sim_init(&sim);
	sim_io(&sim, &io);
	sim.now_step = 700;
	sim.ready_at = 1000;
	error = ace_io_poll8(&io, 0x83, 0xFF, 0xF5, 100, 500);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(sim.reads8, 2);
	sim_init(&sim);
	sim_io(&sim, &io);
	sim.now_step = 700;
	sim.ready_at = 1000;
	error = ace_io_poll16(&io, 0x0E, 0xFFFF, 0xBEEF, 100, 500);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(sim.reads16, 2);

	/*
	 * A clock that runs backwards counts as no time passing.  The clock
	 * reads 1000 at the start, then 900 (backwards: no time), then 1100
	 * (100 since the start, the deadline).  The reads are the first, the
	 * second after the backwards reading, and the extra one: three reads.
	 */
	sim_init(&sim);
	sim_io(&sim, &io);
	sim.script[0] = 1000;
	sim.script[1] = 900;
	sim.script[2] = 1100;
	sim.script_len = 3;
	error = ace_io_poll32(&io, 0x08, 0x1, 0x1, 10, 100);
	CHECK_EQ_INT(error, ETIMEDOUT);
	CHECK_EQ_U32(sim.reads32, 3);

	/* A register that never matches takes exactly the two reads. */
	sim_init(&sim);
	sim_io(&sim, &io);
	sim.now_step = 700;
	error = ace_io_poll32(&io, 0x08, 0x1, 0x1, 100, 500);
	CHECK_EQ_INT(error, ETIMEDOUT);
	CHECK_EQ_U32(sim.reads32, 2);
}

static void
test_poll_bad(void)
{
	struct sim sim;
	struct drv_ace_io io;
	int error;

	/* A missing table or a zero interval is refused. */
	sim_init(&sim);
	sim_io(&sim, &io);
	error = ace_io_poll32(NULL, 0x08, 0x1, 0x1, 10, 100);
	CHECK_EQ_INT(error, EINVAL);
	error = ace_io_poll32(&io, 0x08, 0x1, 0x1, 0, 100);
	CHECK_EQ_INT(error, EINVAL);
	error = ace_io_poll_fast(NULL, 0x08, 0x1, 0x1, 400, 100);
	CHECK_EQ_INT(error, EINVAL);
	CHECK_EQ_U32(sim.reads32, 0);

	/* A table that lacks the read of the width is refused. */
	io.read8 = NULL;
	error = ace_io_poll8(&io, 0x83, 0x1, 0x1, 10, 100);
	CHECK_EQ_INT(error, EINVAL);
	io.read16 = NULL;
	error = ace_io_poll16(&io, 0x0E, 0x1, 0x1, 10, 100);
	CHECK_EQ_INT(error, EINVAL);
	io.read32 = NULL;
	error = ace_io_poll32(&io, 0x08, 0x1, 0x1, 10, 100);
	CHECK_EQ_INT(error, EINVAL);
	error = ace_io_poll_fast(&io, 0x08, 0x1, 0x1, 400, 100);
	CHECK_EQ_INT(error, EINVAL);

	/* A table that lacks the clock or a wait is refused. */
	sim_io(&sim, &io);
	io.now_us = NULL;
	error = ace_io_poll32(&io, 0x08, 0x1, 0x1, 10, 100);
	CHECK_EQ_INT(error, EINVAL);
	sim_io(&sim, &io);
	io.sleep_us = NULL;
	error = ace_io_poll32(&io, 0x08, 0x1, 0x1, 10, 100);
	CHECK_EQ_INT(error, EINVAL);
	sim_io(&sim, &io);
	io.spin_us = NULL;
	error = ace_io_poll_fast(&io, 0x08, 0x1, 0x1, 400, 100);
	CHECK_EQ_INT(error, EINVAL);
}

static void
test_poll_fast(void)
{
	struct sim sim;
	struct drv_ace_io io;
	unsigned i;
	int error;

	/*
	 * Ready at 3: the reads are at 0, 2 and 4, and the third matches.  Two
	 * busy waits of 2, no sleep.
	 */
	sim_init(&sim);
	sim_io(&sim, &io);
	sim.ready_at = 3;
	error = ace_io_poll_fast(&io, 0x08, 0x1, 0x1,
				 ACE_IO_SPIN_BUDGET_DEFAULT_US, 10000);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(sim.reads32, 3);
	CHECK_EQ_U32(sim.spins, 2);
	CHECK_EQ_U32(sim.sleeps, 0);
	CHECK_EQ_U32(sim.spin_arg[0], 2);
	CHECK_EQ_U32(sim.now, 4);

	/*
	 * The default budget is 400 microseconds.  Ready at 650: the busy
	 * stage reads at 0, 2, ..., 400 (201 reads, 200 waits of 2), then the
	 * sleeping stage waits 100 each time: reads at 500 and 600 fail and the
	 * read at 700 matches.  Three sleeps of 100.
	 */
	CHECK_EQ_U32(ACE_IO_SPIN_BUDGET_DEFAULT_US, 400);
	sim_init(&sim);
	sim_io(&sim, &io);
	sim.ready_at = 650;
	error = ace_io_poll_fast(&io, 0x08, 0x1, 0x1,
				 ACE_IO_SPIN_BUDGET_DEFAULT_US, 10000);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(sim.spins, 200);
	CHECK_EQ_U32(sim.sleeps, 3);
	CHECK_EQ_U32(sim.reads32, 204);
	CHECK_EQ_U32(sim.now, 700);
	for (i = 0; i < 200; i++)
		CHECK_EQ_U32(sim.spin_arg[i], 2);
	for (i = 0; i < 3; i++)
		CHECK_EQ_U32(sim.sleep_arg[i], 100);

	/*
	 * Never ready, budget 400, timeout 1000: 201 busy reads, then sleeps
	 * to 500, 600, 700, 800, 900 and 1000, and at 1000 the deadline has
	 * passed, so one more read and the timeout: 208 reads, 6 sleeps.
	 */
	sim_init(&sim);
	sim_io(&sim, &io);
	error = ace_io_poll_fast(&io, 0x08, 0x1, 0x1, 400, 1000);
	CHECK_EQ_INT(error, ETIMEDOUT);
	CHECK_EQ_U32(sim.spins, 200);
	CHECK_EQ_U32(sim.sleeps, 6);
	CHECK_EQ_U32(sim.reads32, 208);
	CHECK_EQ_U32(sim.now, 1000);

	/* A budget of 0 never spends a busy wait. */
	sim_init(&sim);
	sim_io(&sim, &io);
	sim.ready_at = 150;
	error = ace_io_poll_fast(&io, 0x08, 0x1, 0x1, 0, 1000);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(sim.spins, 0);
	CHECK_EQ_U32(sim.sleeps, 2);

	/*
	 * A budget longer than the timeout: reads at 0, 2, ..., 10, and at 10
	 * the deadline of 10 has passed: six reads, one more, 5 busy waits.
	 */
	sim_init(&sim);
	sim_io(&sim, &io);
	error = ace_io_poll_fast(&io, 0x08, 0x1, 0x1, 400, 10);
	CHECK_EQ_INT(error, ETIMEDOUT);
	CHECK_EQ_U32(sim.spins, 5);
	CHECK_EQ_U32(sim.sleeps, 0);
	CHECK_EQ_U32(sim.reads32, 7);

	/* A match found by the read after the deadline is accepted. */
	sim_init(&sim);
	sim_io(&sim, &io);
	sim.now_step = 700;
	sim.ready_at = 1000;
	error = ace_io_poll_fast(&io, 0x08, 0x1, 0x1, 0, 500);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(sim.reads32, 2);
}

struct stop {
	unsigned calls;
	/* The call number (counting from 1) from which a stop is requested. */
	unsigned from;
	unsigned answer;
};

static int
stop_requested(
	void *context)
{
	struct stop *stop = context;

	stop->calls++;
	if (stop->from != 0 && stop->calls >= stop->from)
		return (int)stop->answer;
	return 0;
}

static void
test_cancel(void)
{
	struct sim sim;
	struct drv_ace_io io;
	struct stop stop;
	struct ace_cancel cancel;
	int error;

	/* No port, a port without a hook, and a hook that answers. */
	CHECK_EQ_INT(ace_cancel_requested(NULL), 0);
	cancel.requested = NULL;
	cancel.context = NULL;
	CHECK_EQ_INT(ace_cancel_requested(&cancel), 0);
	stop.calls = 0;
	stop.from = 0;
	stop.answer = 5;
	cancel.requested = stop_requested;
	cancel.context = &stop;
	CHECK_EQ_INT(ace_cancel_requested(&cancel), 0);
	CHECK_EQ_U32(stop.calls, 1);
	stop.from = 1;
	CHECK_EQ_INT(ace_cancel_requested(&cancel), 1);
	CHECK_EQ_U32(stop.calls, 2);

	/* 250 ms is slept as 100, 100 and 50, with no stop. */
	sim_init(&sim);
	sim_io(&sim, &io);
	error = ace_io_sleep_cancel(&io, NULL, 250);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(sim.sleeps, 3);
	CHECK_EQ_U32(sim.sleep_arg[0], 100000);
	CHECK_EQ_U32(sim.sleep_arg[1], 100000);
	CHECK_EQ_U32(sim.sleep_arg[2], 50000);

	/* A time that is a multiple of the step ends on a whole slice. */
	sim_init(&sim);
	sim_io(&sim, &io);
	error = ace_io_sleep_cancel(&io, NULL, 200);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(sim.sleeps, 2);

	/* A time one above the step is a slice of 100 and a slice of 1. */
	sim_init(&sim);
	sim_io(&sim, &io);
	error = ace_io_sleep_cancel(&io, NULL, 101);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(sim.sleeps, 2);
	CHECK_EQ_U32(sim.sleep_arg[0], 100000);
	CHECK_EQ_U32(sim.sleep_arg[1], 1000);

	/* A time below the step is a single slice. */
	sim_init(&sim);
	sim_io(&sim, &io);
	error = ace_io_sleep_cancel(&io, NULL, 7);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(sim.sleeps, 1);
	CHECK_EQ_U32(sim.sleep_arg[0], 7000);

	/* Time 0 returns at once and does not ask the port. */
	sim_init(&sim);
	sim_io(&sim, &io);
	stop.calls = 0;
	stop.from = 1;
	error = ace_io_sleep_cancel(&io, &cancel, 0);
	CHECK_EQ_INT(error, 0);
	CHECK_EQ_U32(sim.sleeps, 0);
	CHECK_EQ_U32(stop.calls, 0);

	/* A stop that was already requested returns without sleeping. */
	sim_init(&sim);
	sim_io(&sim, &io);
	stop.calls = 0;
	stop.from = 1;
	error = ace_io_sleep_cancel(&io, &cancel, 1000);
	CHECK_EQ_INT(error, ECANCELED);
	CHECK_EQ_U32(sim.sleeps, 0);

	/*
	 * A stop requested from the third look on: the first look is on entry,
	 * the second after the first slice, the third after the second.  Two
	 * slices were slept.
	 */
	sim_init(&sim);
	sim_io(&sim, &io);
	stop.calls = 0;
	stop.from = 3;
	error = ace_io_sleep_cancel(&io, &cancel, 1000);
	CHECK_EQ_INT(error, ECANCELED);
	CHECK_EQ_U32(sim.sleeps, 2);
	CHECK_EQ_U32(stop.calls, 3);

	/* A stop that comes during the last slice is still reported. */
	sim_init(&sim);
	sim_io(&sim, &io);
	stop.calls = 0;
	stop.from = 2;
	error = ace_io_sleep_cancel(&io, &cancel, 100);
	CHECK_EQ_INT(error, ECANCELED);
	CHECK_EQ_U32(sim.sleeps, 1);

	/* The longest time does not overflow the slicing. */
	sim_init(&sim);
	sim_io(&sim, &io);
	stop.calls = 0;
	stop.from = 4;
	error = ace_io_sleep_cancel(&io, &cancel, 0xFFFFFFFFU);
	CHECK_EQ_INT(error, ECANCELED);
	CHECK_EQ_U32(sim.sleeps, 3);
	CHECK_EQ_U32(sim.sleep_arg[2], 100000);

	/* Bad tables. */
	error = ace_io_sleep_cancel(NULL, NULL, 10);
	CHECK_EQ_INT(error, EINVAL);
	sim_init(&sim);
	sim_io(&sim, &io);
	io.sleep_us = NULL;
	error = ace_io_sleep_cancel(&io, NULL, 10);
	CHECK_EQ_INT(error, EINVAL);
}

int
main(void)
{
	static void (*const cases[])(void) = {
		test_poll_widths,
		test_poll_steps,
		test_poll_timeout,
		test_poll_bad,
		test_poll_fast,
		test_cancel
	};
	unsigned index;
	int failed;

	failed = 0;
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		fake_kern_reset();
		cases[index]();
		if (fake_kern_finish() != 0) {
			fprintf(stderr, "t-io: case %u failed\n", index);
			failed = 1;
		}
	}
	return failed;
}
