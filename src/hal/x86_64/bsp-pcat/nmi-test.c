/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The NMI test hook.
 *
 * It exists to make a real machine take NMIs that are not a panic stop, so
 * that the NMI path can be checked under load.  It is compiled only when the
 * kernel is configured with AMD64_NMI_TEST, and even then does nothing unless
 * the boot command line carries amd64.nmi-test=SECONDS,ROUNDS.
 *
 * SECONDS after the first tick the hook sends round 0, and one more round a
 * second after that, ROUNDS rounds in all.  A round is one NMI broadcast to
 * every other CPU; even rounds are sent from CPU 0 and odd rounds from another
 * CPU, so that CPU 0 receives some too.  A machine with one CPU sends each round to itself.
 * Each CPU's report line shows up in the kernel log as "amd64: NMI cpu=...".
 */

#ifdef AMD64_NMI_TEST

#include <hal/hal.h>
#include "lapic.h"
#include "nmi-test.h"
#include "nmi-test-policy.h"

/*
 * Where the hook is: 0 not looked at yet, 1 being set up by one CPU, 2 set up.
 * Moves forward only.
 */
static uint32_t hook_state;

/* Whether the boot parameter asked for rounds; written before hook_state becomes 2. */
static uint32_t hook_armed;

/* The delay of the first round and the number of rounds, from the parameter. */
static uint32_t hook_seconds;
static uint32_t hook_rounds;

/* The counter value at the first tick, from which the rounds are timed. */
static uint64_t hook_start;

/* How many rounds were claimed so far; each is claimed by one CPU only. */
static uint32_t hook_fired;

static void hook_setup(void);

/*
 * Runs at every scheduler tick of cpu, in the tick's interrupt.
 */
void
amd64_nmi_test_tick(
	hal_cpu_id_t cpu)
{
	uint64_t counter;
	uint64_t frequency;
	uint32_t state;
	uint32_t expected;
	uint32_t fired;
	uint32_t cpu_count;
	int claimed;
	int due;
	int sender;
	int ok;
	int error;

	/* Sets the hook up once, on the first tick of any CPU. */
	state = __atomic_load_n(&hook_state, __ATOMIC_ACQUIRE);
	if (state == 0U) {
		expected = 0U;
		claimed = __atomic_compare_exchange_n(&hook_state,
						      &expected,
						      1U,
						      0,
						      __ATOMIC_ACQ_REL,
						      __ATOMIC_ACQUIRE);
		if (claimed) {
			hook_setup();
			__atomic_store_n(&hook_state, 2U, __ATOMIC_RELEASE);
		}
		return;
	}

	/* Waits for the setup to finish, and stops here when nothing was asked. */
	if (state != 2U)
		return;
	if (hook_armed == 0U)
		return;

	/* Looks at the next round. */
	fired = __atomic_load_n(&hook_fired, __ATOMIC_ACQUIRE);
	if (fired >= hook_rounds)
		return;

	/* Reads how long the hook has run. */
	ok = hal_rtc_read_counter(&counter, &frequency);
	if (!ok)
		return;

	/* Leaves a round that is not due yet. */
	due = amd64_nmi_test_due(hook_seconds, hook_rounds, fired, counter - hook_start, frequency);
	if (!due)
		return;

	/* Leaves a round that another CPU should send. */
	cpu_count = hal_cpu_count();
	sender = amd64_nmi_test_sender_ok(fired, (uint32_t)cpu, cpu_count);
	if (!sender)
		return;

	/* Claims the round, so that two CPUs never send it twice. */
	expected = fired;
	claimed = __atomic_compare_exchange_n(&hook_fired,
					      &expected,
					      fired + 1U,
					      0,
					      __ATOMIC_ACQ_REL,
					      __ATOMIC_ACQUIRE);
	if (!claimed)
		return;

	/* Sends the NMI burst: to every other CPU, or to this CPU when it is the only one. */
	error = amd64_lapic_test_nmi(cpu_count <= 1U);
	hal_printf("amd64 nmi-test: round %u of %u sent from cpu %u (error %d)\n",
		   fired + 1U,
		   hook_rounds,
		   (uint32_t)cpu,
		   error);
}

/*
 * Reads the boot parameter and starts the clock of the rounds.
 */
static void
hook_setup(void)
{
	const char *text;
	uint64_t frequency;
	int found;
	int ok;

	/* Looks for the parameter in the boot command line. */
	hook_armed = 0;
	text = hal_get_arch_handoff("boot.command-line");
	found = amd64_nmi_test_parse(text, 3072U, &hook_seconds, &hook_rounds);
	if (!found)
		return;

	/* Starts timing from now. */
	ok = hal_rtc_read_counter(&hook_start, &frequency);
	if (!ok)
		return;

	/* Arms the hook and says so. */
	hook_armed = 1;
	hal_printf("amd64 nmi-test: armed, first round after %u s, %u rounds\n", hook_seconds, hook_rounds);
}

#endif /* AMD64_NMI_TEST */
