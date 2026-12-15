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
 * SECONDS after the hook is armed (the first tick at which the timecounter
 * reads) the hook sends round 0, and one more round a
 * second after that, ROUNDS rounds in all.  A round is one NMI broadcast to
 * every other CPU; even rounds are sent from CPU 0 and odd rounds from another
 * CPU, so that CPU 0 receives some too.  A machine with one CPU sends each round to itself.
 *
 * What the hook observes does not depend on how the NMI path prints.  The NMI
 * path calls amd64_nmi_test_received(), which only adds one to a per-CPU
 * count of the ring the NMI hit.  Everything the hook says is written to the
 * kernel log (dmesg) with kern_logf() from the tick, an ordinary interrupt
 * that may take the log's lock, and never from the NMI.  The lines are:
 *
 *   - "armed" once the timecounter can be read, or "not armed" when it still
 *     cannot be read after AMD64_NMI_TEST_WAIT_MS.  The timecounter is chosen
 *     some time after the first tick, so the hook tries again at later ticks.
 *   - One line for each round sent.
 *   - Two seconds after the last round, one line for each CPU with the NMIs it
 *     received against the NMIs it should have, then a "done" line with the
 *     totals and the result (PASS, SEND-ERROR, LOST, EXTRA or NO-RING3).
 *   - A line naming the console path the kernel log sees, and last a line
 *     written with hal_printf(), whose presence in dmesg tells whether the
 *     HAL's own output reaches the kernel log on this boot.
 */

#ifdef AMD64_NMI_TEST

#include <hal/hal.h>
#include <kern/klog.h>
#include "../bsp.h"
#include "../defs.h"
#include "lapic.h"
#include "nmi-test.h"
#include "nmi-test-policy.h"

/*
 * Where the hook is, moving forward only:
 *   0 not looked at yet;
 *   1 the boot parameter is being read by one CPU;
 *   2 the parameter was given and the hook waits for the timecounter;
 *   3 one CPU is arming the hook or giving up;
 *   4 settled: hook_armed tells whether rounds are sent.
 */
static uint32_t hook_state;

/* How many milliseconds of CPU 0's ticks found the timecounter unreadable; added by CPU 0's tick only. */
static uint32_t hook_waited_ms;

/* Whether the hook was armed; written before hook_state becomes 4. */
static uint32_t hook_armed;

/* The delay of the first round and the number of rounds, from the parameter. */
static uint32_t hook_seconds;
static uint32_t hook_rounds;

/* The counter value when the hook was armed, from which the rounds are timed. */
static uint64_t hook_start;

/* How many rounds were claimed so far; each is claimed by one CPU only. */
static uint32_t hook_fired;

/* How many rounds the sender reported as failed. */
static uint32_t hook_errors;

/* Whether one CPU has claimed the summary: 0 not yet, 1 claimed.  Moves forward only. */
static uint32_t hook_summarized;

/*
 * What each CPU counted, by CPU number.  The ring counts are added by that
 * CPU's NMI path and the sent count by its tick, always atomically; the
 * summary reads them atomically as well.
 */
static struct amd64_nmi_test_tally hook_tally[AMD64_SMP_MAX_CPUS];

/* The summary's copy of hook_tally, static because it is too large for an interrupt stack. */
static struct amd64_nmi_test_tally hook_snapshot[AMD64_SMP_MAX_CPUS];

static int hook_setup(void);
static void hook_wait(hal_cpu_id_t cpu);
static void hook_summarize(uint32_t fired);
static void hook_report(void);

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
	uint32_t destinations;
	int claimed;
	int due;
	int sender;
	int ok;
	int error;

	/* Reads the parameter once, on the first tick of any CPU. */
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
			/* Waits for the timecounter when the parameter was given, and settles when it was not. */
			if (hook_setup())
				__atomic_store_n(&hook_state, 2U, __ATOMIC_RELEASE);
			else
				__atomic_store_n(&hook_state, 4U, __ATOMIC_RELEASE);
		}
		return;
	}

	/* Tries to arm the hook at a later tick, while the timecounter is not readable yet. */
	if (state == 2U) {
		hook_wait(cpu);
		return;
	}

	/* Waits for the setup or the arming to finish. */
	if (state != 4U)
		return;

	/* Stops here when the hook was not armed. */
	if (hook_armed == 0U)
		return;

	/* Looks at the next round. */
	fired = __atomic_load_n(&hook_fired, __ATOMIC_ACQUIRE);
	if (fired >= hook_rounds) {
		/* Every round was sent: sums them up once the last NMIs were counted. */
		hook_summarize(fired);
		return;
	}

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

	/* Counts the round for this sender when it went out, and as an error when it did not. */
	if (error == 0 && (uint32_t)cpu < AMD64_SMP_MAX_CPUS)
		__atomic_fetch_add(&hook_tally[cpu].sent, 1U, __ATOMIC_RELAXED);
	else
		__atomic_fetch_add(&hook_errors, 1U, __ATOMIC_RELAXED);

	/* Reports the round; the destinations are every other CPU, or this CPU alone on a one-CPU machine. */
	destinations = 1U;
	if (cpu_count > 1U)
		destinations = cpu_count - 1U;
	kern_logf("amd64 nmi-test: round %u of %u sent from cpu %u to %u cpus (error %d)\n",
		  fired + 1U,
		  hook_rounds,
		  (uint32_t)cpu,
		  destinations,
		  error);
}

/*
 * Counts one NMI taken by cpu, by the ring it hit.
 *
 * Runs in the NMI itself: it does one atomic addition and calls nothing that
 * takes a lock, logs or prints.
 */
void
amd64_nmi_test_received(
	uint32_t cpu,
	uint64_t cs)
{
	uint32_t ring;

	/* Ignores a CPU the tally has no slot for. */
	if (cpu >= AMD64_SMP_MAX_CPUS)
		return;

	/* Adds the NMI to the count of the ring it interrupted. */
	ring = amd64_nmi_test_ring(cs);
	if (ring == 3U)
		__atomic_fetch_add(&hook_tally[cpu].ring3, 1U, __ATOMIC_RELAXED);
	else
		__atomic_fetch_add(&hook_tally[cpu].ring0, 1U, __ATOMIC_RELAXED);
}

/*
 * Reads the boot parameter, and tells whether it was given.
 */
static int
hook_setup(void)
{
	const char *text;
	int found;

	/* Looks for the parameter in the boot command line. */
	hook_armed = 0;
	text = hal_get_arch_handoff("boot.command-line");
	found = amd64_nmi_test_parse(text, 3072U, &hook_seconds, &hook_rounds);

	/* Succeeded: the caller waits for the timecounter when the parameter was given. */
	return found;
}

/*
 * Arms the hook at the first tick that can read the timecounter, or gives up after the wait.
 *
 * Runs at every tick while hook_state is 2.  Only CPU 0's ticks add to the
 * wait, so that the limit does not shorten with the number of CPUs; the CPU
 * that moves the state from 2 to 3 is the only one that arms or gives up.
 */
static void
hook_wait(
	hal_cpu_id_t cpu)
{
	enum amd64_nmi_test_wait step;
	uint64_t counter;
	uint64_t frequency;
	uint32_t waited;
	uint32_t added;
	uint32_t expected;
	int claimed;
	int ok;

	/* Tries to read the counter; one without a rate cannot time the rounds. */
	counter = 0;
	frequency = 0;
	ok = hal_rtc_read_counter(&counter, &frequency);
	if (ok && frequency == 0U)
		ok = 0;

	/* Adds this tick to the wait when it found the counter unreadable; only CPU 0's ticks count. */
	waited = __atomic_load_n(&hook_waited_ms, __ATOMIC_RELAXED);
	if (!ok && cpu == 0) {
		added = amd64_nmi_test_tick_ms(hal_rtc_get_tick_hz());
		waited = __atomic_add_fetch(&hook_waited_ms, added, __ATOMIC_RELAXED);
	}

	/* Decides: keeps waiting, arms, or gives up. */
	step = amd64_nmi_test_wait_step(1, ok, waited);
	if (step != AMD64_NMI_TEST_WAIT_ARM && step != AMD64_NMI_TEST_WAIT_GIVE_UP)
		return;

	/* Claims the arming, so that two CPUs never arm or give up twice. */
	expected = 2U;
	claimed = __atomic_compare_exchange_n(&hook_state,
					      &expected,
					      3U,
					      0,
					      __ATOMIC_ACQ_REL,
					      __ATOMIC_ACQUIRE);
	if (!claimed)
		return;

	/* Starts timing from this tick and says so. */
	if (step == AMD64_NMI_TEST_WAIT_ARM) {
		hook_start = counter;
		hook_armed = 1;
		kern_logf("amd64 nmi-test: armed, first round after %u s, %u rounds\n", hook_seconds, hook_rounds);
	} else {
		/* Says why nothing will be sent, since the parameter was given. */
		kern_logf("amd64 nmi-test: not armed, the timecounter is unavailable\n");
	}

	/* Lets the other CPUs' ticks see the result. */
	__atomic_store_n(&hook_state, 4U, __ATOMIC_RELEASE);
}

/*
 * Prints the summary once, when every round was sent and the last NMIs had time to be counted.
 */
static void
hook_summarize(
	uint32_t fired)
{
	uint64_t counter;
	uint64_t frequency;
	uint32_t done;
	uint32_t expected;
	int claimed;
	int due;
	int ok;

	/* Leaves it to the CPU that already has it. */
	done = __atomic_load_n(&hook_summarized, __ATOMIC_ACQUIRE);
	if (done != 0U)
		return;

	/* Reads how long the hook has run. */
	ok = hal_rtc_read_counter(&counter, &frequency);
	if (!ok)
		return;

	/* Waits until the last round's NMIs were counted. */
	due = amd64_nmi_test_summary_due(hook_seconds, hook_rounds, fired, counter - hook_start, frequency);
	if (!due)
		return;

	/* Claims the summary, so that two CPUs never print it twice. */
	expected = 0U;
	claimed = __atomic_compare_exchange_n(&hook_summarized,
					      &expected,
					      1U,
					      0,
					      __ATOMIC_ACQ_REL,
					      __ATOMIC_ACQUIRE);
	if (!claimed)
		return;

	/* Prints it. */
	hook_report();
}

/*
 * Prints each CPU's counts, the totals with the result, and the console diagnostics.
 */
static void
hook_report(void)
{
	void (*console)(int c);
	enum amd64_nmi_test_result result;
	uint32_t cpu_count;
	uint32_t index;
	uint32_t errors;
	uint32_t sent_total;
	uint32_t expected;
	uint32_t received;
	uint32_t received_total;
	uint32_t expected_total;
	uint32_t ring0_total;
	uint32_t ring3_total;
	int quiet;

	/* Covers the CPUs the tally has slots for. */
	cpu_count = hal_cpu_count();
	if (cpu_count > AMD64_SMP_MAX_CPUS)
		cpu_count = AMD64_SMP_MAX_CPUS;

	/* Copies the counts, so that the judgement and the lines show the same numbers. */
	sent_total = 0;
	for (index = 0; index < cpu_count; index++) {
		hook_snapshot[index].ring0 = __atomic_load_n(&hook_tally[index].ring0, __ATOMIC_RELAXED);
		hook_snapshot[index].ring3 = __atomic_load_n(&hook_tally[index].ring3, __ATOMIC_RELAXED);
		hook_snapshot[index].sent = __atomic_load_n(&hook_tally[index].sent, __ATOMIC_RELAXED);
		sent_total += hook_snapshot[index].sent;
	}
	errors = __atomic_load_n(&hook_errors, __ATOMIC_RELAXED);

	/* Judges the counts. */
	result = amd64_nmi_test_judge(hook_rounds, errors, hook_snapshot, cpu_count);

	/* Prints what each CPU received against what it should have, and adds the totals. */
	received_total = 0;
	expected_total = 0;
	ring0_total = 0;
	ring3_total = 0;
	for (index = 0; index < cpu_count; index++) {
		expected = amd64_nmi_test_expected(sent_total, hook_snapshot[index].sent, cpu_count);
		received = hook_snapshot[index].ring0 + hook_snapshot[index].ring3;
		kern_logf("amd64 nmi-test: cpu %u received %u expected %u ring0 %u ring3 %u\n",
			  index,
			  received,
			  expected,
			  hook_snapshot[index].ring0,
			  hook_snapshot[index].ring3);
		received_total += received;
		expected_total += expected;
		ring0_total += hook_snapshot[index].ring0;
		ring3_total += hook_snapshot[index].ring3;
	}

	/* Prints the totals and the result, the line a run is judged by. */
	kern_logf("amd64 nmi-test: done rounds %u sent %u errors %u cpus %u received %u expected %u ring0 %u ring3 %u result %s\n",
		  hook_rounds,
		  sent_total,
		  errors,
		  cpu_count,
		  received_total,
		  expected_total,
		  ring0_total,
		  ring3_total,
		  amd64_nmi_test_result_name(result));

	/* Shows which console path the kernel log sees at this point. */
	console = __atomic_load_n(&kernel_putc, __ATOMIC_ACQUIRE);
	quiet = kern_log_quiet();
	kern_logf("amd64 nmi-test: console kernel_putc %p quiet %d\n", (void *)(uintptr_t)console, quiet);

	/* Writes one line through the HAL's own output; whether it is in dmesg shows how that output reaches the log. */
	hal_printf("amd64 nmi-test: hal_printf probe\n");
}

#endif /* AMD64_NMI_TEST */
