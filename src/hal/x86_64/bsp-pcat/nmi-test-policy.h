/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pure policy of the NMI test hook, shared with host fixtures.
 *
 * The hook is built only into a kernel configured with AMD64_NMI_TEST.  With
 * the boot parameter amd64.nmi-test=SECONDS,ROUNDS it sends ROUNDS bursts of
 * plain NMIs (never the panic stop), the first SECONDS seconds after the first
 * tick and then one per second, to check that an NMI neither kills a process
 * nor stops the machine.
 */

#ifndef KERN_HAL_AMD64_NMI_TEST_POLICY_H
#define KERN_HAL_AMD64_NMI_TEST_POLICY_H

#include <hal/types.h>

/* The largest delay and round count the parameter accepts. */
#define AMD64_NMI_TEST_SECONDS_MAX  86400U
#define AMD64_NMI_TEST_ROUNDS_MAX   1000U

/* How many seconds after the last round the summary waits for the last NMIs to be counted. */
#define AMD64_NMI_TEST_SETTLE_SECONDS 2U

/* How many milliseconds the hook waits for the timecounter before it gives up arming. */
#define AMD64_NMI_TEST_WAIT_MS        30000U

/*
 * The shortest wait, in microseconds, between a tick and the NMIs the tick sends.
 *
 * Every CPU's tick is timed from the same counter at the same period, so all
 * CPUs take their ticks within microseconds of each other.  An NMI sent at
 * the very start of a tick finds its receivers in their own ticks, in ring 0.
 * Waiting this long moves the NMI out of that window.
 */
#define AMD64_NMI_TEST_OFFSET_MIN_US  150U

/* How many microseconds wide the range of waits is: the waits are MIN to MIN + SPAN - 1. */
#define AMD64_NMI_TEST_OFFSET_SPAN_US 600U

/*
 * How far the wait moves from one round to the next, in microseconds.
 *
 * It has no common factor with SPAN_US (211 is prime and does not divide 600),
 * so SPAN_US rounds in a row all wait for different times.
 */
#define AMD64_NMI_TEST_OFFSET_STEP_US 211U

/*
 * What one CPU counted: the NMIs it received in ring 0 and in ring 3, and
 * the rounds it sent.
 */
struct amd64_nmi_test_tally {
	uint32_t ring0;
	uint32_t ring3;
	uint32_t sent;
};

/* What the summary concludes; PASS is the only good outcome. */
enum amd64_nmi_test_result {
	AMD64_NMI_TEST_PASS = 0,
	AMD64_NMI_TEST_SEND_ERROR,
	AMD64_NMI_TEST_LOST,
	AMD64_NMI_TEST_EXTRA,
	AMD64_NMI_TEST_NO_RING3
};

/* What a tick does about arming the hook. */
enum amd64_nmi_test_wait {
	AMD64_NMI_TEST_WAIT_NONE = 0,	/* no parameter was given: nothing to do */
	AMD64_NMI_TEST_WAIT_KEEP,	/* the counter is not readable yet: try again at a later tick */
	AMD64_NMI_TEST_WAIT_ARM,	/* the counter is readable: start the rounds from it */
	AMD64_NMI_TEST_WAIT_GIVE_UP	/* the counter stayed unreadable for too long: stop trying */
};

/*
 * Finds the token amd64.nmi-test=SECONDS,ROUNDS in the boot command line.
 *
 * text is the NUL-terminated command line, at most capacity bytes including
 * the terminator (NULL is allowed and means no line).  The token must start
 * the line or follow a space, tab or line end, and end the line or precede
 * one; SECONDS is 0 to AMD64_NMI_TEST_SECONDS_MAX and ROUNDS is 1 to
 * AMD64_NMI_TEST_ROUNDS_MAX, both plain decimal.  Returns 1 and fills
 * *seconds and *rounds, or 0 and changes nothing when there is no valid token.
 */
int amd64_nmi_test_parse(const char *text, size_t capacity, uint32_t *seconds, uint32_t *rounds);

/*
 * Decides what a tick does about arming the hook.
 *
 * The timecounter is chosen after the first ticks, so the hook cannot start
 * its clock at the first one.  parsed is whether a valid parameter was found,
 * counter_ok whether the counter was readable with a rate at this tick, and
 * waited_ms how many milliseconds of ticks (see amd64_nmi_test_tick_ms) found
 * it unreadable so far, counting this tick when it did.  Returns NONE when
 * parsed is 0, ARM when the counter is readable, GIVE_UP once waited_ms has
 * reached AMD64_NMI_TEST_WAIT_MS, and KEEP otherwise.
 */
enum amd64_nmi_test_wait amd64_nmi_test_wait_step(int parsed, int counter_ok, uint64_t waited_ms);

/*
 * Tells how many milliseconds one tick of a CPU spans at tick_hz ticks a
 * second, at least 1; 1000 for a rate of 0, which is no rate to measure by.
 */
uint32_t amd64_nmi_test_tick_ms(uint32_t tick_hz);

/*
 * Reports whether round number fired (counted from 0) is due.
 *
 * elapsed is the counter time since the hook started and frequency its rate
 * in hertz.  Round r is due from seconds + r seconds on.  False when every
 * round was already sent or frequency is 0.
 */
int amd64_nmi_test_due(uint32_t seconds, uint32_t rounds, uint32_t fired, uint64_t elapsed, uint64_t frequency);

/*
 * Tells how many microseconds round number round (counted from 0) waits in the
 * tick before it sends its NMIs.
 *
 * The result is AMD64_NMI_TEST_OFFSET_MIN_US plus (round times
 * AMD64_NMI_TEST_OFFSET_STEP_US) modulo AMD64_NMI_TEST_OFFSET_SPAN_US, so it is
 * at least MIN_US and below MIN_US + SPAN_US, and the waits of any SPAN_US
 * rounds in a row are all different.  Any round value is accepted.
 */
uint32_t amd64_nmi_test_offset_us(uint32_t round);

/*
 * Reports whether the wait of offset_us microseconds has passed.
 *
 * start and now are two counter values and frequency the counter's rate in
 * hertz.  The counter may have wrapped once between them, so the difference is
 * taken modulo 2 to the 64.  Returns 1 when the difference has reached
 * offset_us microseconds of the counter, and 1 as well when frequency is 0,
 * since a counter without a rate cannot time the wait and the caller must not
 * wait for it forever.  Returns 0 otherwise.
 */
int amd64_nmi_test_offset_reached(uint64_t start, uint64_t now, uint64_t frequency, uint32_t offset_us);

/*
 * Reports whether cpu may send round number fired.
 *
 * Even rounds are sent by CPU 0 and so reach every other CPU, odd rounds by
 * any other CPU and so reach CPU 0 as well.  A machine with one CPU sends
 * every round from CPU 0 to itself.
 */
int amd64_nmi_test_sender_ok(uint32_t fired, uint32_t cpu, uint32_t cpu_count);

/*
 * Reports whether the summary of the hook's rounds is due.
 *
 * It is due once every round was sent (fired is the number of rounds sent so
 * far), the counter shows that the last round's time plus
 * AMD64_NMI_TEST_SETTLE_SECONDS has passed, and rounds is at least 1.
 * elapsed is the counter time since the hook started and frequency its rate in
 * hertz; a frequency of 0 is never due.
 */
int amd64_nmi_test_summary_due(uint32_t seconds, uint32_t rounds, uint32_t fired, uint64_t elapsed, uint64_t frequency);

/*
 * Tells which ring an NMI hit from the code segment selector it saved.
 *
 * Returns 3 when the requested privilege level of cs is 3, and 0 otherwise.
 */
uint32_t amd64_nmi_test_ring(uint64_t cs);

/*
 * Tells how many NMIs a CPU should have received once sent_total rounds were
 * sent in all and the CPU itself sent sent_by_cpu of them.
 *
 * A broadcast goes to every other CPU, so a CPU does not receive the rounds it
 * sent itself.  A machine with one CPU sends each round to itself, so every
 * round is received.
 */
uint32_t amd64_nmi_test_expected(uint32_t sent_total, uint32_t sent_by_cpu, uint32_t cpu_count);

/*
 * Judges the hook's counts, tally holding cpu_count entries.
 *
 * errors is how many rounds the sender reported as failed.  In priority
 * order the result is SEND_ERROR (a failed send, or the CPUs' sent counts do
 * not add up to rounds), LOST (some CPU received fewer than expected, even
 * when another received more), EXTRA (some CPU received more than expected,
 * which a platform NMI can cause), NO_RING3 (no NMI hit ring 3, so the run did
 * not cover it) and PASS.
 */
enum amd64_nmi_test_result amd64_nmi_test_judge(uint32_t rounds, uint32_t errors, const struct amd64_nmi_test_tally *tally, uint32_t cpu_count);

/* Gives the name a result is printed with. */
const char *amd64_nmi_test_result_name(enum amd64_nmi_test_result result);

#endif
