/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The firmware's side of the supervisor's timer.
 *
 * The CLINT's mtime counts at the machine's time base, and each hart has an
 * mtimecmp that raises the machine timer interrupt once mtime reaches it.
 * The SBI's set_timer writes that register; the interrupt is passed on to
 * the supervisor as its timer interrupt, or, on a hart that cannot make that
 * bit pending, as its software interrupt, whose handler looks at the time.
 */

#include "sbi.h"

/*
 * The CLINT's registers: a software interrupt word per hart at the base, a
 * 64-bit compare register per hart and one 64-bit counter.
 *
 * Values referenced: RISC-V Advanced Core Local Interruptor specification
 * 1.0-rc4, the MSWI and MTIMER devices in their SiFive CLINT-compatible
 * layout.
 */
#define CLINT_MTIMECMP_OFFSET		0x4000U
#define CLINT_MTIMECMP_STRIDE		8U
#define CLINT_MTIME_OFFSET		0xbff8U

/* Microseconds in a second. */
#define TIMER_MICROSECONDS		1000000ULL

/*
 * How many reads of a counter that does not move end a wait: a clock that
 * has stopped must not hold the hart for good.
 */
#define TIMER_STALL_READS		1000000U

/*
 * The CLINT's base and the counter's frequency in hertz, set once by the
 * boot hart before any other hart uses the timer; 0 until then.
 */
static uint64_t timer_clint;
static uint32_t timer_timebase;

/*
 * The mip bit a timer interrupt is passed to the supervisor as, decided
 * once: STIP where the machine mode can set it, SSIP otherwise.
 */
static uint64_t timer_notify_bit;

/*
 * Records the CLINT and decides how the supervisor hears of a timer.
 *
 * A hart whose STIP the machine mode cannot set is told with SSIP.  A test
 * build may forbid STIP.
 */
void
sbi_timer_init(
	uint64_t clint_base,
	uint32_t timebase)
{
	uint64_t pending;

	/* Keeps the CLINT and the rate for every later call. */
	timer_clint = clint_base;
	timer_timebase = timebase;

	/* Tries to make STIP pending, reads it back and clears it again. */
	sbi_pending_change(SBI_MIP_STIP, 0);
	SBI_CSR_READ(SBI_CSR_MIP, pending);
	sbi_pending_change(0, SBI_MIP_STIP);

	/* Takes STIP where it holds, and SSIP where it does not. */
	timer_notify_bit = SBI_MIP_SSIP;
	if ((pending & SBI_MIP_STIP) != 0)
		timer_notify_bit = SBI_MIP_STIP;

#ifdef SBI_TEST_FORCE_SSIP
	/* A test build never uses STIP. */
	timer_notify_bit = SBI_MIP_SSIP;
#endif
}

/*
 * Reads the counter.
 *
 * mtime is read as one 64-bit access, the only width every CLINT answers.
 */
uint64_t
sbi_timer_now(
	void)
{
	uint64_t now;

	/* Reads mtime in one access. */
	now = *(volatile uint64_t *)(uintptr_t)(timer_clint + CLINT_MTIME_OFFSET);

	/* Succeeded: the counter's value. */
	return now;
}

/*
 * Tells whether the clock is known yet.
 */
int
sbi_timer_ready(
	void)
{
	/* The CLINT's base is set once, with the time base. */
	if (timer_clint == 0)
		return 0;

	/* Succeeded: the counter can be read. */
	return 1;
}

/*
 * Arms the hart's next timer interrupt, clearing the one pending.
 *
 * Only the calling hart's own number may be given.
 */
void
sbi_timer_set(
	uint64_t hart,
	uint64_t deadline)
{
	volatile uint64_t *compare;

	/* The old timer is no longer pending; an SSIP is the supervisor's to clear. */
	if (timer_notify_bit == SBI_MIP_STIP)
		sbi_pending_change(0, SBI_MIP_STIP);

	/* Writes the deadline in one access, and lets the interrupt in. */
	compare = (volatile uint64_t *)(uintptr_t)(timer_clint + CLINT_MTIMECMP_OFFSET + CLINT_MTIMECMP_STRIDE * hart);
	*compare = deadline;
	SBI_CSR_SET(SBI_CSR_MIE, SBI_MIP_MTIP);
}

/*
 * Answers the machine timer interrupt of the calling hart.
 *
 * A compare that answers one step late can leave an interrupt behind a new
 * deadline, so the time is checked against the register again; a deadline
 * reached is passed to the supervisor and the interrupt masked until the
 * next set_timer.
 */
void
sbi_timer_take(
	uint64_t hart)
{
	volatile uint64_t *compare;
	uint64_t deadline;
	uint64_t now;

	/* Refuses an interrupt the deadline does not justify yet. */
	compare = (volatile uint64_t *)(uintptr_t)(timer_clint + CLINT_MTIMECMP_OFFSET + CLINT_MTIMECMP_STRIDE * hart);
	deadline = *compare;
	now = sbi_timer_now();
	if (now < deadline)
		return;

	/* Masks the machine's timer and tells the supervisor. */
	SBI_CSR_CLEAR(SBI_CSR_MIE, SBI_MIP_MTIP);
	sbi_pending_change(timer_notify_bit, 0);
}

/*
 * Disarms a hart: the farthest deadline, and the interrupt masked.
 *
 * The mask is the calling hart's; another hart's register may only be
 * written.
 */
void
sbi_timer_quiet(
	uint64_t hart)
{
	volatile uint64_t *compare;

	/* Masks first, then moves the deadline out of reach. */
	SBI_CSR_CLEAR(SBI_CSR_MIE, SBI_MIP_MTIP);
	compare = (volatile uint64_t *)(uintptr_t)(timer_clint + CLINT_MTIMECMP_OFFSET + CLINT_MTIMECMP_STRIDE * hart);
	*compare = ~(uint64_t)0;
}

/*
 * Waits at least the given time, as long as the counter moves.
 */
void
sbi_timer_wait_us(
	uint64_t microseconds)
{
	struct sbi_wait wait;
	int over;

	/* Polls until the time has passed, or the counter stays where it is. */
	sbi_timer_wait_begin(&wait, microseconds);
	for (;;) {
		over = sbi_timer_wait_over(&wait);
		if (over)
			break;
	}
}

/*
 * Starts a wait of the given time.
 */
void
sbi_timer_wait_begin(
	struct sbi_wait *wait,
	uint64_t microseconds)
{
	/* Turns the time into counter ticks, rounding up. */
	wait->ticks = (microseconds * timer_timebase + TIMER_MICROSECONDS - 1U) / TIMER_MICROSECONDS;

	/* The count starts from the counter as it is. */
	wait->start = sbi_timer_now();
	wait->last = wait->start;
	wait->still = 0;
}

/*
 * Tells whether a wait is over: its time has passed, or the counter has stayed
 * where it is for TIMER_STALL_READS reads.
 */
int
sbi_timer_wait_over(
	struct sbi_wait *wait)
{
	uint64_t now;

	/* The time has passed. */
	now = sbi_timer_now();
	if (now - wait->start >= wait->ticks)
		return 1;

	/* A counter that moves is waited for. */
	if (now != wait->last) {
		wait->last = now;
		wait->still = 0;

		/* The wait goes on. */
		return 0;
	}

	/* One that never does is given up on. */
	wait->still++;
	if (wait->still >= TIMER_STALL_READS)
		return 1;

	/* Succeeded: the wait goes on. */
	return 0;
}
