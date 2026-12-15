/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for src/hal/x86_64/bsp-pcat/nmi-test-policy.c: how the NMI test
 * hook reads its boot parameter amd64.nmi-test=SECONDS,ROUNDS, when each round
 * is due, and which CPU sends it.
 *
 * Build and run:
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -I. -Iinclude \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     tests/amd64-nmi-test-policy-host-test.c -o build/amd64-nmi-test-policy-host-test && \
 *     ./build/amd64-nmi-test-policy-host-test
 *
 * The expected values are worked out by hand from the parameter's
 * definition: round r is due SECONDS + r seconds after the start, so with a
 * counter of 1000 Hz, 60,5 gives due times of 60000, 61000, ... 64000.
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
static void test_due(void);
static void test_sender(void);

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
	test_due();
	test_sender();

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
