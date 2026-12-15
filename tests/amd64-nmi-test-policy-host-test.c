/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for src/hal/x86_64/bsp-pcat/nmi-test-policy.c: how the NMI test
 * hook reads its boot parameter amd64.nmi-test=SECONDS,ROUNDS, when each round
 * is due, which CPU sends it, when the summary is due, and how the counts the
 * CPUs kept are judged.
 *
 * Build and run:
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -I. -Iinclude \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     tests/amd64-nmi-test-policy-host-test.c -o build/amd64-nmi-test-policy-host-test && \
 *     ./build/amd64-nmi-test-policy-host-test
 *
 * The expected values are worked out by hand from the parameter's
 * definition: round r is due SECONDS + r seconds after the start, so with a
 * counter of 1000 Hz, 60,5 gives due times of 60000, 61000, ... 64000, and the
 * summary two seconds after the last of them, at 66000.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/hal/x86_64/bsp-pcat/nmi-test-policy.c"

static void expect(int condition, const char *what);
static int parse(const char *text, uint32_t *seconds, uint32_t *rounds);
static void test_parse_accepts(void);
static void test_parse_rejects(void);
static void test_parse_limits(void);
static void test_parse_capacity(void);
static void test_wait_step(void);
static void test_tick_ms(void);
static void test_wait_sequence(void);
static void test_due(void);
static void test_offset(void);
static void test_offset_reached(void);
static void test_sender(void);
static void test_summary_due(void);
static void test_ring(void);
static void test_expected(void);
static void test_judge(void);
static void test_result_name(void);
static void make_tally(struct amd64_nmi_test_tally *tally, uint32_t index, uint32_t ring0, uint32_t ring3, uint32_t sent);

/* How many checks failed. */
static int failures;

/*
 * Runs every check and reports whether all passed.
 */
int
main(
	void)
{
	/* Runs the checks. */
	test_parse_accepts();
	test_parse_rejects();
	test_parse_limits();
	test_parse_capacity();
	test_wait_step();
	test_tick_ms();
	test_wait_sequence();
	test_due();
	test_offset();
	test_offset_reached();
	test_sender();
	test_summary_due();
	test_ring();
	test_expected();
	test_judge();
	test_result_name();

	/* Reports the outcome. */
	if (failures != 0) {
		printf("FAIL: %d checks failed\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("PASS\n");
	return 0;
}

/*
 * Records one failed check without stopping the run.
 */
static void
expect(
	int condition,
	const char *what)
{
	/* Names the failed check so a run shows every failure. */
	if (!condition) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

/*
 * Parses a NUL-terminated line with its exact size as the capacity.
 */
static int
parse(
	const char *text,
	uint32_t *seconds,
	uint32_t *rounds)
{
	int found;

	/* Hands over the line with room for exactly its terminator. */
	found = amd64_nmi_test_parse(text, strlen(text) + 1U, seconds, rounds);
	return found;
}

/*
 * Lines that carry the parameter.
 */
static void
test_parse_accepts(void)
{
	uint32_t seconds;
	uint32_t rounds;

	/* The token alone. */
	seconds = 0;
	rounds = 0;
	expect(parse("amd64.nmi-test=60,5", &seconds, &rounds) == 1, "token alone");
	expect(seconds == 60U && rounds == 5U, "token alone values");

	/* Among other parameters, with tabs and a line end around it. */
	seconds = 0;
	rounds = 0;
	expect(parse("kmsg=console\tamd64.nmi-test=0,1\nlogin=console", &seconds, &rounds) == 1, "token among others");
	expect(seconds == 0U && rounds == 1U, "token among others values");

	/* Another token that merely starts like it comes first. */
	seconds = 0;
	rounds = 0;
	expect(parse("amd64.nmi-testx=1,1 amd64.nmi-test=7,9", &seconds, &rounds) == 1, "lookalike before the token");
	expect(seconds == 7U && rounds == 9U, "lookalike before the token values");
}

/*
 * Lines that do not carry a valid parameter leave the outputs alone.
 */
static void
test_parse_rejects(void)
{
	uint32_t seconds;
	uint32_t rounds;

	/* Poisons the outputs to see that a rejection leaves them. */
	seconds = 0x1234U;
	rounds = 0x5678U;

	/* No line, an empty line, other parameters only. */
	expect(amd64_nmi_test_parse(NULL, 16U, &seconds, &rounds) == 0, "no line");
	expect(parse("", &seconds, &rounds) == 0, "empty line");
	expect(parse("kmsg=console login=console", &seconds, &rounds) == 0, "other parameters only");

	/* The name must start a token. */
	expect(parse("xamd64.nmi-test=1,1", &seconds, &rounds) == 0, "prefixed name");

	/* Malformed values. */
	expect(parse("amd64.nmi-test=", &seconds, &rounds) == 0, "no value");
	expect(parse("amd64.nmi-test=60", &seconds, &rounds) == 0, "one number");
	expect(parse("amd64.nmi-test=60,", &seconds, &rounds) == 0, "no rounds");
	expect(parse("amd64.nmi-test=,5", &seconds, &rounds) == 0, "no seconds");
	expect(parse("amd64.nmi-test=60,5x", &seconds, &rounds) == 0, "trailing junk");
	expect(parse("amd64.nmi-test=60,5,1", &seconds, &rounds) == 0, "third number");
	expect(parse("amd64.nmi-test=60:5", &seconds, &rounds) == 0, "wrong separator between the numbers");
	expect(parse("amd64.nmi-test=60 5", &seconds, &rounds) == 0, "space between the numbers");
	expect(parse("amd64.nmi-test=-1,5", &seconds, &rounds) == 0, "negative seconds");
	expect(parse("amd64.nmi-test=60,0", &seconds, &rounds) == 0, "zero rounds");

	/* Nothing was written by any of them. */
	expect(seconds == 0x1234U && rounds == 0x5678U, "rejections leave the outputs alone");
}

/*
 * The largest accepted values and the first refused ones.
 */
static void
test_parse_limits(void)
{
	uint32_t seconds;
	uint32_t rounds;

	/* The edges inside. */
	seconds = 0;
	rounds = 0;
	expect(parse("amd64.nmi-test=86400,1000", &seconds, &rounds) == 1, "largest values");
	expect(seconds == 86400U && rounds == 1000U, "largest values read back");

	/* One past each. */
	expect(parse("amd64.nmi-test=86401,5", &seconds, &rounds) == 0, "seconds one too many");
	expect(parse("amd64.nmi-test=60,1001", &seconds, &rounds) == 0, "rounds one too many");

	/* A number that would wrap a 32-bit value. */
	expect(parse("amd64.nmi-test=99999999999999999999,5", &seconds, &rounds) == 0, "huge seconds");
	expect(parse("amd64.nmi-test=60,4294967297", &seconds, &rounds) == 0, "huge rounds");
}

/*
 * The scan never reads past the capacity.
 */
static void
test_parse_capacity(void)
{
	char text[32];
	char *heap;
	uint32_t seconds;
	uint32_t rounds;

	/* A token that ends exactly at the capacity has no terminator inside it: refused. */
	memset(text, 'x', sizeof(text));
	memcpy(text, "amd64.nmi-test=60,5", 19);
	seconds = 0;
	rounds = 0;
	expect(amd64_nmi_test_parse(text, 19U, &seconds, &rounds) == 0, "token ending at the capacity is unterminated");

	/* With the terminator as the last byte of the capacity it is read. */
	text[19] = '\0';
	expect(amd64_nmi_test_parse(text, 20U, &seconds, &rounds) == 1, "token with its terminator at the capacity");
	expect(seconds == 60U && rounds == 5U, "token with its terminator values");

	/* Cut in the middle of the name. */
	expect(amd64_nmi_test_parse(text, 10U, &seconds, &rounds) == 0, "name cut by the capacity");

	/* Cut right after the comma. */
	expect(amd64_nmi_test_parse(text, 17U, &seconds, &rounds) == 0, "rounds cut by the capacity");

	/* A zero capacity reads nothing. */
	expect(amd64_nmi_test_parse(text, 0U, &seconds, &rounds) == 0, "zero capacity");

	/*
	 * A buffer exactly as large as the capacity, holding only the start of
	 * the name: the scan must stop at its end (ASan sees any read past it).
	 */
	heap = malloc(12U);
	if (heap == NULL)
		abort();
	memcpy(heap, "amd64.nmi-te", 12U);
	expect(amd64_nmi_test_parse(heap, 12U, &seconds, &rounds) == 0, "exact heap buffer holding half the name");
	free(heap);
}

/*
 * What one tick does about arming: nothing without the parameter, arm when the counter reads, give up at the limit.
 */
static void
test_wait_step(void)
{
	/* Without the parameter nothing happens, whatever the counter does. */
	expect(amd64_nmi_test_wait_step(0, 0, 0U) == AMD64_NMI_TEST_WAIT_NONE, "no parameter, no counter: nothing");
	expect(amd64_nmi_test_wait_step(0, 1, 0U) == AMD64_NMI_TEST_WAIT_NONE, "no parameter, counter: nothing");
	expect(amd64_nmi_test_wait_step(0, 0, 999999U) == AMD64_NMI_TEST_WAIT_NONE, "no parameter, past the limit: nothing");

	/* A readable counter arms, even after a long wait. */
	expect(amd64_nmi_test_wait_step(1, 1, 0U) == AMD64_NMI_TEST_WAIT_ARM, "counter readable: arm");
	expect(amd64_nmi_test_wait_step(1, 1, AMD64_NMI_TEST_WAIT_MS - 1U) == AMD64_NMI_TEST_WAIT_ARM, "counter readable late: arm");
	expect(amd64_nmi_test_wait_step(1, 1, AMD64_NMI_TEST_WAIT_MS) == AMD64_NMI_TEST_WAIT_ARM, "counter readable at the limit: arm");

	/* An unreadable counter is waited for until the limit, then given up. */
	expect(amd64_nmi_test_wait_step(1, 0, 0U) == AMD64_NMI_TEST_WAIT_KEEP, "counter unreadable: keep waiting");
	expect(amd64_nmi_test_wait_step(1, 0, AMD64_NMI_TEST_WAIT_MS - 1U) == AMD64_NMI_TEST_WAIT_KEEP, "one millisecond short of the limit: keep");
	expect(amd64_nmi_test_wait_step(1, 0, AMD64_NMI_TEST_WAIT_MS) == AMD64_NMI_TEST_WAIT_GIVE_UP, "limit reached: give up");
	expect(amd64_nmi_test_wait_step(1, 0, 999999U) == AMD64_NMI_TEST_WAIT_GIVE_UP, "past the limit: give up");
}

/*
 * The milliseconds one tick spans.
 */
static void
test_tick_ms(void)
{
	/* The fastest and slowest ticks of the HAL, and one between. */
	expect(amd64_nmi_test_tick_ms(1000U) == 1U, "1000 Hz is 1 ms");
	expect(amd64_nmi_test_tick_ms(100U) == 10U, "100 Hz is 10 ms");
	expect(amd64_nmi_test_tick_ms(10U) == 100U, "10 Hz is 100 ms");

	/* A rate that cannot be measured by. */
	expect(amd64_nmi_test_tick_ms(0U) == 1000U, "0 Hz counts a second");
	expect(amd64_nmi_test_tick_ms(4000000000U) == 1U, "a huge rate counts a millisecond");
}

/*
 * Plays a run of ticks: the counter fails unreadable_ticks times and then reads.
 *
 * Mirrors the hook's loop: a tick that finds the counter unreadable adds its
 * span to the wait before the step is decided.  Returns the step that ended the
 * run, and the number of ticks it took in *ticks (0 when the run never ended
 * within max_ticks).
 */
static enum amd64_nmi_test_wait
play_ticks(
	int parsed,
	uint32_t unreadable_ticks,
	uint32_t tick_hz,
	uint32_t max_ticks,
	uint32_t *ticks)
{
	enum amd64_nmi_test_wait step;
	uint64_t waited_ms;
	uint32_t index;
	int ok;

	/* Ticks until the step is neither NONE nor KEEP. */
	waited_ms = 0;
	*ticks = 0;
	for (index = 0; index < max_ticks; index++) {
		ok = index >= unreadable_ticks;
		if (!ok)
			waited_ms += amd64_nmi_test_tick_ms(tick_hz);
		step = amd64_nmi_test_wait_step(parsed, ok, waited_ms);
		if (step == AMD64_NMI_TEST_WAIT_NONE || step == AMD64_NMI_TEST_WAIT_ARM || step == AMD64_NMI_TEST_WAIT_GIVE_UP) {
			*ticks = index + 1U;
			return step;
		}
	}

	/* Still waiting. */
	return AMD64_NMI_TEST_WAIT_KEEP;
}

/*
 * The counter fails N times and reads at the N+1st tick: the hook arms there; if it never reads, it gives up once at the limit.
 */
static void
test_wait_sequence(void)
{
	enum amd64_nmi_test_wait step;
	uint32_t ticks;

	/* N = 0: armed at the first tick. */
	step = play_ticks(1, 0U, 1000U, 100000U, &ticks);
	expect(step == AMD64_NMI_TEST_WAIT_ARM && ticks == 1U, "reads at once: armed at tick 1");

	/* N = 7: unreadable for 7 ticks, armed at the 8th. */
	step = play_ticks(1, 7U, 1000U, 100000U, &ticks);
	expect(step == AMD64_NMI_TEST_WAIT_ARM && ticks == 8U, "unreadable 7 times: armed at tick 8");

	/* N = 29999 at 1000 Hz: 29999 ms waited, still armed at the next tick. */
	step = play_ticks(1, 29999U, 1000U, 100000U, &ticks);
	expect(step == AMD64_NMI_TEST_WAIT_ARM && ticks == 30000U, "unreadable 29999 times at 1000 Hz: armed at tick 30000");

	/* Never readable at 1000 Hz: gives up at the 30000th tick, 30 s. */
	step = play_ticks(1, 0xffffffffU, 1000U, 100000U, &ticks);
	expect(step == AMD64_NMI_TEST_WAIT_GIVE_UP && ticks == 30000U, "never readable at 1000 Hz: gives up at tick 30000");

	/* Never readable at 10 Hz: gives up after 300 ticks, the same 30 s. */
	step = play_ticks(1, 0xffffffffU, 10U, 100000U, &ticks);
	expect(step == AMD64_NMI_TEST_WAIT_GIVE_UP && ticks == 300U, "never readable at 10 Hz: gives up at tick 300");

	/* Readable at tick 301 of 10 Hz is already too late; the 300th tick gave up. */
	step = play_ticks(1, 300U, 10U, 100000U, &ticks);
	expect(step == AMD64_NMI_TEST_WAIT_GIVE_UP && ticks == 300U, "unreadable 300 times at 10 Hz: given up first");

	/* The run ends once: after it ended no further tick is played, so it gave up exactly once. */
	step = play_ticks(1, 0xffffffffU, 1000U, 29999U, &ticks);
	expect(step == AMD64_NMI_TEST_WAIT_KEEP && ticks == 0U, "29999 ticks short of the limit: still waiting");

	/* No parameter: the very first tick ends it with nothing to do. */
	step = play_ticks(0, 0xffffffffU, 1000U, 100000U, &ticks);
	expect(step == AMD64_NMI_TEST_WAIT_NONE && ticks == 1U, "no parameter: nothing at the first tick");
}

/*
 * Round r is due SECONDS + r seconds after the start.
 */
static void
test_due(void)
{
	/* A 1000 Hz counter, 60 seconds, 5 rounds: round 0 is due at 60000. */
	expect(amd64_nmi_test_due(60U, 5U, 0U, 59999U, 1000U) == 0, "round 0 not yet");
	expect(amd64_nmi_test_due(60U, 5U, 0U, 60000U, 1000U) == 1, "round 0 due");
	expect(amd64_nmi_test_due(60U, 5U, 0U, 99999U, 1000U) == 1, "round 0 still due later");

	/* Round 1 is due a second later, at 61000. */
	expect(amd64_nmi_test_due(60U, 5U, 1U, 60999U, 1000U) == 0, "round 1 not yet");
	expect(amd64_nmi_test_due(60U, 5U, 1U, 61000U, 1000U) == 1, "round 1 due");

	/* The last round is 4, at 64000. */
	expect(amd64_nmi_test_due(60U, 5U, 4U, 63999U, 1000U) == 0, "round 4 not yet");
	expect(amd64_nmi_test_due(60U, 5U, 4U, 64000U, 1000U) == 1, "round 4 due");

	/* After the last round nothing is due. */
	expect(amd64_nmi_test_due(60U, 5U, 5U, 999999U, 1000U) == 0, "no round after the last");

	/* Zero seconds starts at once; a zero rate never fires. */
	expect(amd64_nmi_test_due(0U, 1U, 0U, 0U, 1000U) == 1, "zero seconds is due at once");
	expect(amd64_nmi_test_due(0U, 1U, 0U, 12345U, 0U) == 0, "zero frequency never fires");

	/* The largest input does not overflow: 86400 + 999 seconds at 10 GHz. */
	expect(amd64_nmi_test_due(86400U, 1000U, 999U, 87399ULL * 10000000000ULL - 1U, 10000000000ULL) == 0, "largest not yet");
	expect(amd64_nmi_test_due(86400U, 1000U, 999U, 87399ULL * 10000000000ULL, 10000000000ULL) == 1, "largest due");
}

/*
 * Each round waits MIN + (round * STEP) % SPAN microseconds, and SPAN rounds in a row all wait differently.
 */
static void
test_offset(void)
{
	static uint8_t seen[AMD64_NMI_TEST_OFFSET_SPAN_US];
	uint32_t round;
	uint32_t offset;
	uint32_t distinct;
	int in_range;

	/* Round 0 waits the shortest time, and round 1 one step more, worked out by hand: 150 + 211. */
	expect(amd64_nmi_test_offset_us(0U) == 150U, "round 0 waits 150 us");
	expect(amd64_nmi_test_offset_us(1U) == 361U, "round 1 waits 361 us");

	/* Round 3 passes the end of the span: 3 * 211 = 633, 633 - 600 = 33, 150 + 33. */
	expect(amd64_nmi_test_offset_us(3U) == 183U, "round 3 wraps within the span");

	/* Every wait of the first 1000 rounds is in [150, 750). */
	in_range = 1;
	for (round = 0; round < 1000U; round++) {
		offset = amd64_nmi_test_offset_us(round);
		if (offset < 150U || offset >= 750U)
			in_range = 0;
	}
	expect(in_range, "rounds 0 to 999 wait 150 to 749 us");

	/* The first 600 rounds hit 600 different waits. */
	memset(seen, 0, sizeof(seen));
	distinct = 0;
	for (round = 0; round < 600U; round++) {
		offset = amd64_nmi_test_offset_us(round);
		if (offset >= 150U && offset < 750U && seen[offset - 150U] == 0U) {
			seen[offset - 150U] = 1U;
			distinct++;
		}
	}
	expect(distinct == 600U, "rounds 0 to 599 wait 600 different times");

	/* The largest round number does not overflow: 4294967295 * 211 mod 600 = 45, so 195. */
	expect(amd64_nmi_test_offset_us(0xffffffffU) == 195U, "largest round does not overflow");
}

/*
 * The wait has passed once the counter moved offset_us microseconds of its rate.
 */
static void
test_offset_reached(void)
{
	/* A 1 GHz counter, 150 us: 150000 steps; one short is not enough. */
	expect(amd64_nmi_test_offset_reached(1000U, 1000U + 149999U, 1000000000ULL, 150U) == 0, "149999 steps of 150000 not yet");
	expect(amd64_nmi_test_offset_reached(1000U, 1000U + 150000U, 1000000000ULL, 150U) == 1, "150000 steps reached");
	expect(amd64_nmi_test_offset_reached(1000U, 1000U + 900000U, 1000000000ULL, 150U) == 1, "well past is reached");
	expect(amd64_nmi_test_offset_reached(1000U, 1000U, 1000000000ULL, 150U) == 0, "no time passed is not reached");

	/* A counter without a rate cannot time the wait, so it is never waited for. */
	expect(amd64_nmi_test_offset_reached(0U, 0U, 0U, 150U) == 1, "zero frequency is reached");

	/* A 5 GHz counter and 749 us: 3745000 steps, with no overflow in the product. */
	expect(amd64_nmi_test_offset_reached(0U, 3744999U, 5000000000ULL, 749U) == 0, "5 GHz 749 us not yet");
	expect(amd64_nmi_test_offset_reached(0U, 3745000U, 5000000000ULL, 749U) == 1, "5 GHz 749 us reached");

	/* A rate that is not a whole number of megahertz: 3579545 Hz, 150 us is 536.93 steps, which counts as 536 whole steps. */
	expect(amd64_nmi_test_offset_reached(0U, 535U, 3579545ULL, 150U) == 0, "3579545 Hz 535 steps not yet");
	expect(amd64_nmi_test_offset_reached(0U, 536U, 3579545ULL, 150U) == 1, "3579545 Hz 536 steps reached");

	/* The same rate at 749 us: 2681.08 steps; the whole steps must reach the floor of it, 2681. */
	expect(amd64_nmi_test_offset_reached(0U, 2680U, 3579545ULL, 749U) == 0, "3579545 Hz 749 us not yet");
	expect(amd64_nmi_test_offset_reached(0U, 2681U, 3579545ULL, 749U) == 1, "3579545 Hz 749 us reached");

	/* A rate near the top of what 64 bits could hold times the offset: still no overflow. */
	expect(amd64_nmi_test_offset_reached(0U, 748999999999ULL, 1000000000000000ULL, 749U) == 0, "1e15 Hz 749 us not yet");
	expect(amd64_nmi_test_offset_reached(0U, 749000000000ULL, 1000000000000000ULL, 749U) == 1, "1e15 Hz 749 us reached");

	/* The counter wrapped once: from 2^64 - 10 to 149989 is 149999 steps, then 150000. */
	expect(amd64_nmi_test_offset_reached(0xfffffffffffffff6ULL, 149989ULL, 1000000000ULL, 150U) == 0, "wrapped counter 149999 steps not yet");
	expect(amd64_nmi_test_offset_reached(0xfffffffffffffff6ULL, 149990ULL, 1000000000ULL, 150U) == 1, "wrapped counter 150000 steps reached");
}

/*
 * Even rounds come from CPU 0, odd rounds from another CPU.
 */
static void
test_sender(void)
{
	/* Four CPUs: round 0 and 2 from CPU 0 only. */
	expect(amd64_nmi_test_sender_ok(0U, 0U, 4U) == 1, "round 0 from CPU 0");
	expect(amd64_nmi_test_sender_ok(0U, 1U, 4U) == 0, "round 0 not from CPU 1");
	expect(amd64_nmi_test_sender_ok(2U, 0U, 4U) == 1, "round 2 from CPU 0");
	expect(amd64_nmi_test_sender_ok(2U, 3U, 4U) == 0, "round 2 not from CPU 3");

	/* Round 1 and 3 from any CPU but 0. */
	expect(amd64_nmi_test_sender_ok(1U, 0U, 4U) == 0, "round 1 not from CPU 0");
	expect(amd64_nmi_test_sender_ok(1U, 1U, 4U) == 1, "round 1 from CPU 1");
	expect(amd64_nmi_test_sender_ok(3U, 3U, 4U) == 1, "round 3 from CPU 3");

	/* One CPU: every round from CPU 0. */
	expect(amd64_nmi_test_sender_ok(0U, 0U, 1U) == 1, "single CPU even round");
	expect(amd64_nmi_test_sender_ok(1U, 0U, 1U) == 1, "single CPU odd round");
	expect(amd64_nmi_test_sender_ok(1U, 1U, 1U) == 0, "single CPU other CPU number");
}

/*
 * The summary is due two seconds after the last round's time, and never before every round was sent.
 */
static void
test_summary_due(void)
{
	/* A 1000 Hz counter, 60 seconds, 5 rounds: the last round is at 64000, the summary at 66000. */
	expect(amd64_nmi_test_summary_due(60U, 5U, 5U, 65999U, 1000U) == 0, "summary not yet");
	expect(amd64_nmi_test_summary_due(60U, 5U, 5U, 66000U, 1000U) == 1, "summary due");
	expect(amd64_nmi_test_summary_due(60U, 5U, 5U, 999999U, 1000U) == 1, "summary still due later");

	/* A round still to send holds the summary back, however late it is. */
	expect(amd64_nmi_test_summary_due(60U, 5U, 4U, 999999U, 1000U) == 0, "summary waits for the last round");
	expect(amd64_nmi_test_summary_due(60U, 5U, 0U, 999999U, 1000U) == 0, "summary waits for the first round");

	/* A counter without a rate, and a hook without rounds, never summarize. */
	expect(amd64_nmi_test_summary_due(60U, 5U, 5U, 999999U, 0U) == 0, "summary needs a counter rate");
	expect(amd64_nmi_test_summary_due(60U, 0U, 0U, 999999U, 1000U) == 0, "summary needs a round");

	/* One round at once: the settle time alone. */
	expect(amd64_nmi_test_summary_due(0U, 1U, 1U, 1999U, 1000U) == 0, "one round not yet");
	expect(amd64_nmi_test_summary_due(0U, 1U, 1U, 2000U, 1000U) == 1, "one round due");

	/* The largest input does not overflow: 86400 + 999 + 2 seconds at 10 GHz. */
	expect(amd64_nmi_test_summary_due(86400U, 1000U, 1000U, 87401ULL * 10000000000ULL - 1U, 10000000000ULL) == 0, "largest summary not yet");
	expect(amd64_nmi_test_summary_due(86400U, 1000U, 1000U, 87401ULL * 10000000000ULL, 10000000000ULL) == 1, "largest summary due");
}

/*
 * Only a privilege level of 3 in the selector is ring 3.
 */
static void
test_ring(void)
{
	/* The kernel selectors, and the odd one with bit 0 set. */
	expect(amd64_nmi_test_ring(0x08U) == 0U, "kernel code selector");
	expect(amd64_nmi_test_ring(0x10U) == 0U, "kernel data selector");
	expect(amd64_nmi_test_ring(0x09U) == 0U, "selector with only bit 0 set");
	expect(amd64_nmi_test_ring(0x0aU) == 0U, "selector with only bit 1 set");

	/* The user selectors. */
	expect(amd64_nmi_test_ring(0x1bU) == 3U, "user code selector 0x1b");
	expect(amd64_nmi_test_ring(0x23U) == 3U, "user selector 0x23");
	expect(amd64_nmi_test_ring(0x2bU) == 3U, "user selector 0x2b");
	expect(amd64_nmi_test_ring(0x33U) == 3U, "user selector 0x33");

	/* Bits above the selector do not matter. */
	expect(amd64_nmi_test_ring(0xffffffffffff0008ULL) == 0U, "upper bits with ring 0");
	expect(amd64_nmi_test_ring(0xffffffffffff001bULL) == 3U, "upper bits with ring 3");
}

/*
 * A broadcast skips its sender.
 */
static void
test_expected(void)
{
	static const uint32_t sent_by_cpu[4] = { 3U, 1U, 1U, 0U };
	uint32_t total;
	uint32_t cpu;

	/* Four CPUs, five rounds, CPU 0 sent 3 and CPUs 1 and 2 sent 1 each. */
	expect(amd64_nmi_test_expected(5U, 3U, 4U) == 2U, "expected on the CPU that sent most");
	expect(amd64_nmi_test_expected(5U, 1U, 4U) == 4U, "expected on a CPU that sent one");
	expect(amd64_nmi_test_expected(5U, 0U, 4U) == 5U, "expected on a CPU that sent none");

	/* Over all CPUs it adds up to rounds times the other CPUs. */
	total = 0;
	for (cpu = 0; cpu < 4U; cpu++)
		total += amd64_nmi_test_expected(5U, sent_by_cpu[cpu], 4U);
	expect(total == 15U, "expected over all CPUs is rounds times others");

	/* One CPU receives each round it sent itself. */
	expect(amd64_nmi_test_expected(5U, 5U, 1U) == 5U, "expected on a single CPU");

	/* A sent count above the total leaves nothing to expect. */
	expect(amd64_nmi_test_expected(5U, 6U, 4U) == 0U, "expected with an impossible sent count");
}

/*
 * Fills one entry of a tally.
 */
static void
make_tally(
	struct amd64_nmi_test_tally *tally,
	uint32_t index,
	uint32_t ring0,
	uint32_t ring3,
	uint32_t sent)
{
	/* Writes the three counts of the CPU. */
	tally[index].ring0 = ring0;
	tally[index].ring3 = ring3;
	tally[index].sent = sent;
}

/*
 * The result follows the fixed priority: send errors, lost, extra, no ring 3, pass.
 */
static void
test_judge(void)
{
	struct amd64_nmi_test_tally tally[4];

	/* Four CPUs, five rounds: CPU 0 sent 3, CPUs 1 and 2 one each; the receipts are 2, 4, 4 and 5. */
	memset(tally, 0, sizeof(tally));
	make_tally(tally, 0, 1U, 1U, 3U);
	make_tally(tally, 1, 3U, 1U, 1U);
	make_tally(tally, 2, 4U, 0U, 1U);
	make_tally(tally, 3, 4U, 1U, 0U);
	expect(amd64_nmi_test_judge(5U, 0U, tally, 4U) == AMD64_NMI_TEST_PASS, "judge pass");

	/* A failed send is reported first, even with every count right. */
	expect(amd64_nmi_test_judge(5U, 1U, tally, 4U) == AMD64_NMI_TEST_SEND_ERROR, "judge send error");

	/* Sent counts that do not add up to the rounds, short and long. */
	expect(amd64_nmi_test_judge(6U, 0U, tally, 4U) == AMD64_NMI_TEST_SEND_ERROR, "judge too few sent");
	expect(amd64_nmi_test_judge(4U, 0U, tally, 4U) == AMD64_NMI_TEST_SEND_ERROR, "judge too many sent");

	/* A CPU that received one NMI too few. */
	make_tally(tally, 2, 3U, 0U, 1U);
	expect(amd64_nmi_test_judge(5U, 0U, tally, 4U) == AMD64_NMI_TEST_LOST, "judge lost");

	/* A CPU that received one NMI too many. */
	make_tally(tally, 2, 5U, 0U, 1U);
	expect(amd64_nmi_test_judge(5U, 0U, tally, 4U) == AMD64_NMI_TEST_EXTRA, "judge extra");

	/* Both at once: the lost one decides, whichever CPU comes first. */
	make_tally(tally, 1, 3U, 0U, 1U);
	expect(amd64_nmi_test_judge(5U, 0U, tally, 4U) == AMD64_NMI_TEST_LOST, "judge lost wins over extra");
	make_tally(tally, 1, 3U, 2U, 1U);
	make_tally(tally, 2, 3U, 0U, 1U);
	make_tally(tally, 3, 4U, 1U, 0U);
	expect(amd64_nmi_test_judge(5U, 0U, tally, 4U) == AMD64_NMI_TEST_LOST, "judge lost wins over earlier extra");

	/* Every receipt right but none in ring 3. */
	make_tally(tally, 0, 2U, 0U, 3U);
	make_tally(tally, 1, 4U, 0U, 1U);
	make_tally(tally, 2, 4U, 0U, 1U);
	make_tally(tally, 3, 5U, 0U, 0U);
	expect(amd64_nmi_test_judge(5U, 0U, tally, 4U) == AMD64_NMI_TEST_NO_RING3, "judge no ring 3");

	/* One CPU receiving its own five rounds, in ring 3. */
	memset(tally, 0, sizeof(tally));
	make_tally(tally, 0, 2U, 3U, 5U);
	expect(amd64_nmi_test_judge(5U, 0U, tally, 1U) == AMD64_NMI_TEST_PASS, "judge single CPU pass");
	make_tally(tally, 0, 2U, 2U, 5U);
	expect(amd64_nmi_test_judge(5U, 0U, tally, 1U) == AMD64_NMI_TEST_LOST, "judge single CPU lost");
}

/*
 * Each result has the name the summary line shows.
 */
static void
test_result_name(void)
{
	/* The five results. */
	expect(strcmp(amd64_nmi_test_result_name(AMD64_NMI_TEST_PASS), "PASS") == 0, "name PASS");
	expect(strcmp(amd64_nmi_test_result_name(AMD64_NMI_TEST_SEND_ERROR), "SEND-ERROR") == 0, "name SEND-ERROR");
	expect(strcmp(amd64_nmi_test_result_name(AMD64_NMI_TEST_LOST), "LOST") == 0, "name LOST");
	expect(strcmp(amd64_nmi_test_result_name(AMD64_NMI_TEST_EXTRA), "EXTRA") == 0, "name EXTRA");
	expect(strcmp(amd64_nmi_test_result_name(AMD64_NMI_TEST_NO_RING3), "NO-RING3") == 0, "name NO-RING3");

	/* A value outside the enumeration. */
	expect(strcmp(amd64_nmi_test_result_name((enum amd64_nmi_test_result)99), "UNKNOWN") == 0, "name of an unknown result");
}
