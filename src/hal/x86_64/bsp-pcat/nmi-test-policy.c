/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pure policy of the NMI test hook.
 */

#include "nmi-test-policy.h"

/* The name of the boot parameter, including its equals sign. */
static const char parameter_name[] = "amd64.nmi-test=";

static int is_separator(char c);
static int parse_number(const char *text, size_t capacity, size_t *position, uint32_t limit, uint32_t *value);

/*
 * Finds the token amd64.nmi-test=SECONDS,ROUNDS in the boot command line.
 */
int
amd64_nmi_test_parse(
	const char *text,
	size_t capacity,
	uint32_t *seconds,
	uint32_t *rounds)
{
	uint32_t parsed_seconds;
	uint32_t parsed_rounds;
	size_t position;
	size_t index;
	size_t name_length;
	int same;
	int ok;

	/* No line, no token. */
	if (text == NULL)
		return 0;

	/* Looks at every token start in the line. */
	name_length = sizeof(parameter_name) - 1U;
	position = 0;
	while (position < capacity && text[position] != '\0') {
		/* Skips the separators between tokens. */
		if (is_separator(text[position])) {
			position++;
			continue;
		}

		/* Compares the token's start with the parameter name. */
		same = 1;
		for (index = 0; index < name_length; index++) {
			if (position + index >= capacity || text[position + index] != parameter_name[index]) {
				same = 0;
				break;
			}
		}

		/* Reads SECONDS,ROUNDS of the matching token. */
		if (same) {
			position += name_length;
			ok = parse_number(text, capacity, &position, AMD64_NMI_TEST_SECONDS_MAX, &parsed_seconds);
			if (ok && position < capacity && text[position] == ',') {
				position++;
				ok = parse_number(text, capacity, &position, AMD64_NMI_TEST_ROUNDS_MAX, &parsed_rounds);
			} else {
				ok = 0;
			}

			/* The token must end here and ROUNDS must be at least 1. */
			if (ok && parsed_rounds >= 1U &&
			    position < capacity &&
			    (text[position] == '\0' || is_separator(text[position]))) {
				*seconds = parsed_seconds;
				*rounds = parsed_rounds;
				return 1;
			}

			/* A malformed token is not the one wanted; the line has no other. */
			return 0;
		}

		/* Passes over the rest of this token. */
		while (position < capacity && text[position] != '\0' && !is_separator(text[position]))
			position++;
	}

	/* No such token. */
	return 0;
}

/*
 * Decides what a tick does about arming the hook.
 */
enum amd64_nmi_test_wait
amd64_nmi_test_wait_step(
	int parsed,
	int counter_ok,
	uint64_t waited_ms)
{
	/* Without the parameter there is nothing to arm. */
	if (!parsed)
		return AMD64_NMI_TEST_WAIT_NONE;

	/* A readable counter starts the rounds. */
	if (counter_ok)
		return AMD64_NMI_TEST_WAIT_ARM;

	/* A counter that stayed unreadable for the whole wait is not coming. */
	if (waited_ms >= AMD64_NMI_TEST_WAIT_MS)
		return AMD64_NMI_TEST_WAIT_GIVE_UP;

	/* Tries again at a later tick. */
	return AMD64_NMI_TEST_WAIT_KEEP;
}

/*
 * Tells how many milliseconds one tick of a CPU spans.
 */
uint32_t
amd64_nmi_test_tick_ms(
	uint32_t tick_hz)
{
	/* A rate of 0 has no period to divide by; counts a whole second. */
	if (tick_hz == 0U)
		return 1000U;

	/* A rate above 1000 Hz still counts a millisecond, so that the wait is never endless. */
	if (tick_hz > 1000U)
		return 1U;

	/* Succeeded: the period of the rate in milliseconds. */
	return 1000U / tick_hz;
}

/*
 * Reports whether round number fired (counted from 0) is due.
 */
int
amd64_nmi_test_due(
	uint32_t seconds,
	uint32_t rounds,
	uint32_t fired,
	uint64_t elapsed,
	uint64_t frequency)
{
	uint64_t target;

	/* Every round was sent already, or the counter has no rate. */
	if (fired >= rounds)
		return 0;
	if (frequency == 0U)
		return 0;

	/* Round r is due seconds + r seconds after the start; the product fits 64 bits for any accepted input. */
	target = ((uint64_t)seconds + (uint64_t)fired) * frequency;
	if (elapsed < target)
		return 0;

	/* Succeeded: the round is due. */
	return 1;
}

/*
 * Tells how many microseconds round number round waits before it sends.
 */
uint32_t
amd64_nmi_test_offset_us(
	uint32_t round)
{
	uint64_t spread;

	/* Moves each round by one step within the span; the product is taken in 64 bits. */
	spread = ((uint64_t)round * AMD64_NMI_TEST_OFFSET_STEP_US) % AMD64_NMI_TEST_OFFSET_SPAN_US;

	/* Succeeded: the wait is the shortest one plus the spread. */
	return AMD64_NMI_TEST_OFFSET_MIN_US + (uint32_t)spread;
}

/*
 * Reports whether the wait of offset_us microseconds has passed.
 */
int
amd64_nmi_test_offset_reached(
	uint64_t start,
	uint64_t now,
	uint64_t frequency,
	uint32_t offset_us)
{
	uint64_t elapsed;
	uint64_t whole;
	uint64_t part;
	uint64_t needed;

	/* A counter without a rate cannot time the wait, and the caller must not wait for it. */
	if (frequency == 0U)
		return 1;

	/* Takes the time passed; the subtraction is right even when the counter wrapped once. */
	elapsed = now - start;

	/*
	 * Turns microseconds into counter steps without overflowing: the whole
	 * millions of hertz first, then the remainder, whose product with the
	 * offset is far below 2 to the 64.
	 */
	whole = (frequency / 1000000U) * offset_us;
	part = ((frequency % 1000000U) * offset_us) / 1000000U;
	needed = whole + part;

	/* Not enough time has passed yet. */
	if (elapsed < needed)
		return 0;

	/* Succeeded: the wait has passed. */
	return 1;
}

/*
 * Reports whether cpu may send round number fired.
 */
int
amd64_nmi_test_sender_ok(
	uint32_t fired,
	uint32_t cpu,
	uint32_t cpu_count)
{
	/* A single CPU sends every round, to itself. */
	if (cpu_count <= 1U)
		return cpu == 0U;

	/* Even rounds come from CPU 0, to reach every other CPU. */
	if ((fired & 1U) == 0U)
		return cpu == 0U;

	/* Odd rounds come from another CPU, to reach CPU 0. */
	return cpu != 0U;
}

/*
 * Reports whether the summary of the hook's rounds is due.
 */
int
amd64_nmi_test_summary_due(
	uint32_t seconds,
	uint32_t rounds,
	uint32_t fired,
	uint64_t elapsed,
	uint64_t frequency)
{
	uint64_t target;

	/* A hook that sends no round has nothing to sum up. */
	if (rounds == 0U)
		return 0;

	/* A round is still to be sent. */
	if (fired < rounds)
		return 0;

	/* A counter without a rate cannot time the wait. */
	if (frequency == 0U)
		return 0;

	/* The last round is sent rounds - 1 seconds after the first; the NMIs it sent need the settle time to be counted. */
	target = ((uint64_t)seconds + (uint64_t)rounds - 1U + AMD64_NMI_TEST_SETTLE_SECONDS) * frequency;
	if (elapsed < target)
		return 0;

	/* Succeeded: the summary is due. */
	return 1;
}

/*
 * Tells which ring an NMI hit from the code segment selector it saved.
 */
uint32_t
amd64_nmi_test_ring(
	uint64_t cs)
{
	/* The low two bits of the selector are the privilege level of the interrupted code. */
	if ((cs & 3U) == 3U)
		return 3U;

	/* Anything else ran in the kernel. */
	return 0U;
}

/*
 * Tells how many NMIs a CPU should have received.
 */
uint32_t
amd64_nmi_test_expected(
	uint32_t sent_total,
	uint32_t sent_by_cpu,
	uint32_t cpu_count)
{
	/* A single CPU sends each round to itself, so it receives every one. */
	if (cpu_count <= 1U)
		return sent_total;

	/* A count that cannot be right leaves nothing to expect. */
	if (sent_by_cpu > sent_total)
		return 0U;

	/* A broadcast skips its sender, so the CPU receives the rounds the others sent. */
	return sent_total - sent_by_cpu;
}

/*
 * Judges the hook's counts, tally holding cpu_count entries.
 */
enum amd64_nmi_test_result
amd64_nmi_test_judge(
	uint32_t rounds,
	uint32_t errors,
	const struct amd64_nmi_test_tally *tally,
	uint32_t cpu_count)
{
	uint64_t sent_total;
	uint64_t ring3_total;
	uint64_t received;
	uint32_t expected;
	uint32_t index;
	int lost;
	int extra;

	/* Adds up what the CPUs sent and what hit ring 3. */
	sent_total = 0;
	ring3_total = 0;
	for (index = 0; index < cpu_count; index++) {
		sent_total += tally[index].sent;
		ring3_total += tally[index].ring3;
	}

	/* A send that failed leaves the counts without a meaning. */
	if (errors != 0U)
		return AMD64_NMI_TEST_SEND_ERROR;

	/* The CPUs must have sent exactly the rounds that were asked for. */
	if (sent_total != (uint64_t)rounds)
		return AMD64_NMI_TEST_SEND_ERROR;

	/* Compares what each CPU received with what it should have; the whole set is read before any verdict. */
	lost = 0;
	extra = 0;
	for (index = 0; index < cpu_count; index++) {
		expected = amd64_nmi_test_expected((uint32_t)sent_total, tally[index].sent, cpu_count);
		received = (uint64_t)tally[index].ring0 + (uint64_t)tally[index].ring3;
		if (received < (uint64_t)expected)
			lost = 1;
		else if (received > (uint64_t)expected)
			extra = 1;
	}

	/* A missing NMI is the worst finding, even when another CPU received too many. */
	if (lost)
		return AMD64_NMI_TEST_LOST;

	/* More NMIs than were sent mean something else raised one. */
	if (extra)
		return AMD64_NMI_TEST_EXTRA;

	/* A run that never interrupted user mode did not test the ring-3 path. */
	if (ring3_total == 0U)
		return AMD64_NMI_TEST_NO_RING3;

	/* Succeeded: every CPU received what was sent, and ring 3 was hit. */
	return AMD64_NMI_TEST_PASS;
}

/*
 * Gives the name a result is printed with.
 */
const char *
amd64_nmi_test_result_name(
	enum amd64_nmi_test_result result)
{
	/* Names each result by the word the summary line shows. */
	switch (result) {
	case AMD64_NMI_TEST_PASS:
		return "PASS";
	case AMD64_NMI_TEST_SEND_ERROR:
		return "SEND-ERROR";
	case AMD64_NMI_TEST_LOST:
		return "LOST";
	case AMD64_NMI_TEST_EXTRA:
		return "EXTRA";
	case AMD64_NMI_TEST_NO_RING3:
		return "NO-RING3";
	}

	/* A value outside the enumeration has no name. */
	return "UNKNOWN";
}

/* Reports whether c separates tokens in the boot command line. */
static int
is_separator(
	char c)
{
	/* Space, tab and the line ends. */
	if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
		return 1;

	/* Anything else is part of a token. */
	return 0;
}

/*
 * Reads a plain decimal number of at least one digit, at most limit, at *position.
 */
static int
parse_number(
	const char *text,
	size_t capacity,
	size_t *position,
	uint32_t limit,
	uint32_t *value)
{
	uint32_t number;
	uint32_t digit;
	size_t at;
	size_t digits;

	/* Reads digits, stopping the moment the value passes the limit. */
	number = 0;
	digits = 0;
	at = *position;
	while (at < capacity && text[at] >= '0' && text[at] <= '9') {
		digit = (uint32_t)(text[at] - '0');
		number = number * 10U + digit;
		if (number > limit)
			return 0;
		digits++;
		at++;
	}

	/* A number needs at least one digit. */
	if (digits == 0)
		return 0;

	/* Succeeded: hands back the value and where it ended. */
	*value = number;
	*position = at;
	return 1;
}
