/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the panic policy in src/kern/panic.c: the reading of the
 * boot parameters panic.action=, panic.wait= and panic.test=, the check of
 * a value's form, the wait and the countdown, and the decision a nested
 * panic takes.
 *
 * The kernel source is included, so the policy functions run as they are
 * built.  The rest of panic.c is in the object file too; nothing here calls
 * it, and the linker drops it with --gc-sections, so nothing it needs is
 * defined.
 *
 * Every line is handed to the policy in a heap block of exactly its
 * length, so the address sanitizer reports a read past the capacity.  The
 * expected values are worked out by hand from the rules of the parameters,
 * not taken from what the code answers.
 *
 * Build and run from the top of the tree (clang the same way):
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -Iinclude -Isrc \
 *     -ffunction-sections -Wl,--gc-sections \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     tests/panic-policy-host-test.c -o build/tmp/panic-policy-host-test && \
 *     build/tmp/panic-policy-host-test
 *
 * The last line is "PASS" or "FAIL".
 */

#include "../src/kern/panic.c"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How many checks failed. */
static int failures;

/* How many checks ran. */
static int checks;

static void expect(int condition, const char *what);
static unsigned read_exact(const char *bytes, size_t length, struct kern_panic_policy *policy);
static void expect_policy(const char *name, const char *line, unsigned bits, enum kern_panic_action action, uint32_t wait, enum kern_panic_test_kind kind, uint32_t seconds);
static int value_ok(enum kern_panic_parameter parameter, const char *value);
static void test_defaults(void);
static void test_action(void);
static void test_token_boundaries(void);
static void test_wait(void);
static void test_test(void);
static void test_combined(void);
static void test_value_check(void);
static void test_wait_over(void);
static void test_seconds_left(void);
static void test_reentry(void);
static void test_random(void);

int
main(void)
{
	/* Runs the checks. */
	test_defaults();
	test_action();
	test_token_boundaries();
	test_wait();
	test_test();
	test_combined();
	test_value_check();
	test_wait_over();
	test_seconds_left();
	test_reentry();
	test_random();

	/* Reports. */
	printf("%d checks, %d failed\n", checks, failures);
	printf("%s\n", failures == 0 ? "PASS" : "FAIL");

	return failures == 0 ? 0 : 1;
}

/*
 * Counts a check and reports it when it fails.
 */
static void
expect(
	int condition,
	const char *what)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL: %s\n", what);
	}
}

/*
 * Reads a line held in a heap block of exactly length bytes.
 */
static unsigned
read_exact(
	const char *bytes,
	size_t length,
	struct kern_panic_policy *policy)
{
	char *block;
	unsigned bits;

	/* A block of exactly the length (one byte when it is empty). */
	block = malloc(length == 0U ? 1U : length);
	if (block == NULL)
		abort();
	memcpy(block, bytes, length);

	bits = kern_panic_policy_read(block, length, policy);
	free(block);

	return bits;
}

/*
 * Reads a terminated line and compares every field of the policy.
 */
static void
expect_policy(
	const char *name,
	const char *line,
	unsigned bits,
	enum kern_panic_action action,
	uint32_t wait,
	enum kern_panic_test_kind kind,
	uint32_t seconds)
{
	struct kern_panic_policy policy;
	unsigned got;
	char what[256];

	/* The terminator is not part of the line given to the policy here. */
	got = read_exact(line, strlen(line), &policy);

	snprintf(what, sizeof(what), "%s: bits %#x want %#x", name, got, bits);
	expect(got == bits, what);
	snprintf(what, sizeof(what), "%s: action %d want %d", name,
		 (int)policy.action, (int)action);
	expect(policy.action == action, what);
	snprintf(what, sizeof(what), "%s: wait %u want %u", name,
		 (unsigned)policy.wait_seconds, (unsigned)wait);
	expect(policy.wait_seconds == wait, what);
	snprintf(what, sizeof(what), "%s: test kind %d want %d", name,
		 (int)policy.test_kind, (int)kind);
	expect(policy.test_kind == kind, what);
	snprintf(what, sizeof(what), "%s: test seconds %u want %u", name,
		 (unsigned)policy.test_seconds, (unsigned)seconds);
	expect(policy.test_seconds == seconds, what);
}

/*
 * Checks a terminated value's form with the length of its text.
 */
static int
value_ok(
	enum kern_panic_parameter parameter,
	const char *value)
{
	size_t length;
	char *block;
	int answer;

	/* A heap block of exactly the length. */
	length = strlen(value);
	block = malloc(length == 0U ? 1U : length);
	if (block == NULL)
		abort();
	memcpy(block, value, length);

	answer = kern_panic_value_check(parameter, block, length);
	free(block);

	return answer;
}

/*
 * T1: no line, and an empty line, give the defaults.
 */
static void
test_defaults(void)
{
	struct kern_panic_policy policy;

	expect(kern_panic_policy_read(NULL, 0U, &policy) == 0U, "T1 NULL line bits");
	expect(policy.action == KERN_PANIC_ACTION_REBOOT, "T1 NULL line action");
	expect(policy.wait_seconds == 10U, "T1 NULL line wait");
	expect(policy.test_kind == KERN_PANIC_TEST_NONE, "T1 NULL line kind");
	expect(policy.test_seconds == 0U, "T1 NULL line seconds");

	/* A missing line gives the defaults whatever capacity comes with it. */
	expect(kern_panic_policy_read(NULL, 100U, &policy) == 0U, "T1 NULL line with capacity bits");
	expect(policy.action == KERN_PANIC_ACTION_REBOOT, "T1 NULL line with capacity action");

	expect_policy("T1 empty", "", 0U, KERN_PANIC_ACTION_REBOOT, 10U,
		      KERN_PANIC_TEST_NONE, 0U);

	/* The default function fills the same values over junk. */
	memset(&policy, 0x55, sizeof(policy));
	kern_panic_policy_default(&policy);
	expect(policy.action == KERN_PANIC_ACTION_REBOOT, "T1 default action");
	expect(policy.wait_seconds == 10U, "T1 default wait");
	expect(policy.test_kind == KERN_PANIC_TEST_NONE, "T1 default kind");
	expect(policy.test_seconds == 0U, "T1 default seconds");
}

/*
 * T2: panic.action=.
 */
static void
test_action(void)
{
	expect_policy("T2 halt", "panic.action=halt", 0U,
		      KERN_PANIC_ACTION_HALT, 10U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T2 reboot", "panic.action=reboot", 0U,
		      KERN_PANIC_ACTION_REBOOT, 10U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T2 reboto", "panic.action=reboto",
		      KERN_PANIC_POLICY_BAD_ACTION, KERN_PANIC_ACTION_REBOOT,
		      10U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T2 empty value", "panic.action=",
		      KERN_PANIC_POLICY_BAD_ACTION, KERN_PANIC_ACTION_REBOOT,
		      10U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T2 Linux panic=", "panic=10", 0U,
		      KERN_PANIC_ACTION_REBOOT, 10U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T2 twice", "panic.action=halt panic.action=halt",
		      KERN_PANIC_POLICY_BAD_ACTION, KERN_PANIC_ACTION_REBOOT,
		      10U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T2 twice, different", "panic.action=halt panic.action=reboot",
		      KERN_PANIC_POLICY_BAD_ACTION, KERN_PANIC_ACTION_REBOOT,
		      10U, KERN_PANIC_TEST_NONE, 0U);
}

/*
 * T3: what makes a token, and what does not.
 */
static void
test_token_boundaries(void)
{
	struct kern_panic_policy policy;
	static const char with_nul[] = "panic.action=halt\0panic.wait=3";
	static const char cut[] = "panic.action=halt";

	expect_policy("T3 inside another value", "rootpart=PARTLABEL=panic.action=halt",
		      0U, KERN_PANIC_ACTION_REBOOT, 10U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T3 prefix x", "xpanic.action=halt", 0U,
		      KERN_PANIC_ACTION_REBOOT, 10U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T3 name longer", "panic.actionx=halt", 0U,
		      KERN_PANIC_ACTION_REBOOT, 10U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T3 name differs inside", "panic.actiox=halt", 0U,
		      KERN_PANIC_ACTION_REBOOT, 10U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T3 other name of the same length", "abcdefghijkl=halt", 0U,
		      KERN_PANIC_ACTION_REBOOT, 10U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T3 wait name differs", "panic.waix=3", 0U,
		      KERN_PANIC_ACTION_REBOOT, 10U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T3 test name differs", "panic.tesx=5", 0U,
		      KERN_PANIC_ACTION_REBOOT, 10U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T3 tab cr lf", "\tpanic.action=halt\r\n", 0U,
		      KERN_PANIC_ACTION_HALT, 10U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T3 space", " panic.action=halt ", 0U,
		      KERN_PANIC_ACTION_HALT, 10U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T3 cr between", "a=b\rpanic.action=halt", 0U,
		      KERN_PANIC_ACTION_HALT, 10U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T3 lf between", "a=b\npanic.action=halt", 0U,
		      KERN_PANIC_ACTION_HALT, 10U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T3 tab between", "a=b\tpanic.action=halt", 0U,
		      KERN_PANIC_ACTION_HALT, 10U, KERN_PANIC_TEST_NONE, 0U);

	/* A terminator inside the capacity ends the line. */
	expect(read_exact(with_nul, sizeof(with_nul), &policy) == 0U, "T3 nul bits");
	expect(policy.action == KERN_PANIC_ACTION_HALT, "T3 nul action");
	expect(policy.wait_seconds == 10U, "T3 nul wait");

	/* A line cut at 12 bytes ends inside the name, before the '='. */
	expect(read_exact(cut, 12U, &policy) == 0U, "T3 cut bits");
	expect(policy.action == KERN_PANIC_ACTION_REBOOT, "T3 cut action");

	/* A line cut at 13 bytes ends at the '=': the value is empty. */
	expect(read_exact(cut, 13U, &policy) == KERN_PANIC_POLICY_BAD_ACTION, "T3 cut at = bits");
	expect(policy.action == KERN_PANIC_ACTION_REBOOT, "T3 cut at = action");

	/* A line cut inside the value reads the value up to the capacity. */
	expect(read_exact(cut, 15U, &policy) == KERN_PANIC_POLICY_BAD_ACTION, "T3 cut in value bits");
}

/*
 * T4: panic.wait=.
 */
static void
test_wait(void)
{
	expect_policy("T4 0", "panic.wait=0", 0U, KERN_PANIC_ACTION_REBOOT,
		      0U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T4 3600", "panic.wait=3600", 0U, KERN_PANIC_ACTION_REBOOT,
		      3600U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T4 3601", "panic.wait=3601", KERN_PANIC_POLICY_CLAMPED_WAIT,
		      KERN_PANIC_ACTION_REBOOT, 3600U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T4 999999", "panic.wait=999999", KERN_PANIC_POLICY_CLAMPED_WAIT,
		      KERN_PANIC_ACTION_REBOOT, 3600U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T4 seven digits", "panic.wait=1234567", KERN_PANIC_POLICY_BAD_WAIT,
		      KERN_PANIC_ACTION_REBOOT, 10U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T4 minus", "panic.wait=-1", KERN_PANIC_POLICY_BAD_WAIT,
		      KERN_PANIC_ACTION_REBOOT, 10U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T4 1x", "panic.wait=1x", KERN_PANIC_POLICY_BAD_WAIT,
		      KERN_PANIC_ACTION_REBOOT, 10U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T4 empty", "panic.wait=", KERN_PANIC_POLICY_BAD_WAIT,
		      KERN_PANIC_ACTION_REBOOT, 10U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T4 007", "panic.wait=007", 0U, KERN_PANIC_ACTION_REBOOT,
		      7U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T4 000000", "panic.wait=000000", 0U, KERN_PANIC_ACTION_REBOOT,
		      0U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T4 twice", "panic.wait=3 panic.wait=4", KERN_PANIC_POLICY_BAD_WAIT,
		      KERN_PANIC_ACTION_REBOOT, 10U, KERN_PANIC_TEST_NONE, 0U);
}

/*
 * T5: panic.test=.
 */
static void
test_test(void)
{
	expect_policy("T5 60", "panic.test=60", 0U, KERN_PANIC_ACTION_REBOOT,
		      10U, KERN_PANIC_TEST_FATAL, 60U);
	expect_policy("T5 60,fatal", "panic.test=60,fatal", 0U,
		      KERN_PANIC_ACTION_REBOOT, 10U, KERN_PANIC_TEST_FATAL, 60U);
	expect_policy("T5 60,fault", "panic.test=60,fault", 0U,
		      KERN_PANIC_ACTION_REBOOT, 10U, KERN_PANIC_TEST_FAULT, 60U);
	expect_policy("T5 60,hal", "panic.test=60,hal", 0U,
		      KERN_PANIC_ACTION_REBOOT, 10U, KERN_PANIC_TEST_HAL, 60U);
	expect_policy("T5 60,HAL", "panic.test=60,HAL", KERN_PANIC_POLICY_BAD_TEST,
		      KERN_PANIC_ACTION_REBOOT, 10U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T5 60,ha", "panic.test=60,ha", KERN_PANIC_POLICY_BAD_TEST,
		      KERN_PANIC_ACTION_REBOOT, 10U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T5 60,halt", "panic.test=60,halt", KERN_PANIC_POLICY_BAD_TEST,
		      KERN_PANIC_ACTION_REBOOT, 10U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T5 0", "panic.test=0", KERN_PANIC_POLICY_BAD_TEST,
		      KERN_PANIC_ACTION_REBOOT, 10U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T5 86400", "panic.test=86400", 0U,
		      KERN_PANIC_ACTION_REBOOT, 10U, KERN_PANIC_TEST_FATAL, 86400U);
	expect_policy("T5 86401", "panic.test=86401", KERN_PANIC_POLICY_BAD_TEST,
		      KERN_PANIC_ACTION_REBOOT, 10U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T5 trailing comma", "panic.test=60,", KERN_PANIC_POLICY_BAD_TEST,
		      KERN_PANIC_ACTION_REBOOT, 10U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T5 unknown kind", "panic.test=60,oops", KERN_PANIC_POLICY_BAD_TEST,
		      KERN_PANIC_ACTION_REBOOT, 10U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T5 no digits", "panic.test=,fault", KERN_PANIC_POLICY_BAD_TEST,
		      KERN_PANIC_ACTION_REBOOT, 10U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T5 extra", "panic.test=60,fault,x", KERN_PANIC_POLICY_BAD_TEST,
		      KERN_PANIC_ACTION_REBOOT, 10U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T5 empty", "panic.test=", KERN_PANIC_POLICY_BAD_TEST,
		      KERN_PANIC_ACTION_REBOOT, 10U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T5 twice", "panic.test=5 panic.test=6", KERN_PANIC_POLICY_BAD_TEST,
		      KERN_PANIC_ACTION_REBOOT, 10U, KERN_PANIC_TEST_NONE, 0U);
	expect_policy("T5 seven digits", "panic.test=1000000", KERN_PANIC_POLICY_BAD_TEST,
		      KERN_PANIC_ACTION_REBOOT, 10U, KERN_PANIC_TEST_NONE, 0U);
}

/*
 * T6: several parameters in one line.
 */
static void
test_combined(void)
{
	expect_policy("T6 all", "boot0=UUID=AB panic.action=halt panic.wait=3 panic.test=5,fault kmsg=quiet",
		      0U, KERN_PANIC_ACTION_HALT, 3U, KERN_PANIC_TEST_FAULT, 5U);

	/* BAD_ACTION | CLAMPED_WAIT | BAD_TEST is 0x1 | 0x4 | 0x8 = 0xd. */
	expect_policy("T6 all wrong", "panic.action=x panic.wait=9999 panic.test=0",
		      0xdU, KERN_PANIC_ACTION_REBOOT, 3600U, KERN_PANIC_TEST_NONE, 0U);
}

/*
 * T7: the form of a value.
 */
static void
test_value_check(void)
{
	static const char halted[] = "halted";
	char *block;

	expect(value_ok(KERN_PANIC_PARAMETER_ACTION, "reboot") == 1, "T7 reboot");
	expect(value_ok(KERN_PANIC_PARAMETER_ACTION, "halt") == 1, "T7 halt");
	expect(value_ok(KERN_PANIC_PARAMETER_ACTION, "Halt") == 0, "T7 Halt");
	expect(value_ok(KERN_PANIC_PARAMETER_ACTION, "haltx") == 0, "T7 haltx");
	expect(value_ok(KERN_PANIC_PARAMETER_ACTION, "") == 0, "T7 action empty");
	expect(value_ok(KERN_PANIC_PARAMETER_ACTION, "hal") == 0, "T7 hal");
	expect(value_ok(KERN_PANIC_PARAMETER_ACTION, "reboo") == 0, "T7 reboo");

	expect(value_ok(KERN_PANIC_PARAMETER_WAIT, "0") == 1, "T7 wait 0");
	expect(value_ok(KERN_PANIC_PARAMETER_WAIT, "123456") == 1, "T7 wait 123456");
	expect(value_ok(KERN_PANIC_PARAMETER_WAIT, "1234567") == 0, "T7 wait 1234567");
	expect(value_ok(KERN_PANIC_PARAMETER_WAIT, "") == 0, "T7 wait empty");
	expect(value_ok(KERN_PANIC_PARAMETER_WAIT, "1a") == 0, "T7 wait 1a");

	expect(value_ok(KERN_PANIC_PARAMETER_TEST, "1") == 1, "T7 test 1");
	expect(value_ok(KERN_PANIC_PARAMETER_TEST, "60,fatal") == 1, "T7 test fatal");
	expect(value_ok(KERN_PANIC_PARAMETER_TEST, "60,fault") == 1, "T7 test fault");
	expect(value_ok(KERN_PANIC_PARAMETER_TEST, "60,hal") == 1, "T7 test hal");
	expect(value_ok(KERN_PANIC_PARAMETER_TEST, "60,hal,") == 0, "T7 test hal comma");
	expect(value_ok(KERN_PANIC_PARAMETER_TEST, "60,") == 0, "T7 test comma");
	expect(value_ok(KERN_PANIC_PARAMETER_TEST, ",fault") == 0, "T7 test no digits");
	expect(value_ok(KERN_PANIC_PARAMETER_TEST, "60,FAULT") == 0, "T7 test upper");
	expect(value_ok(KERN_PANIC_PARAMETER_TEST, "") == 0, "T7 test empty");

	/* The range is not checked by the form. */
	expect(value_ok(KERN_PANIC_PARAMETER_TEST, "0") == 1, "T7 test 0 has the form");
	expect(value_ok(KERN_PANIC_PARAMETER_WAIT, "999999") == 1, "T7 wait 999999 has the form");

	/* A parameter that is not known has no form. */
	expect(value_ok((enum kern_panic_parameter)99, "halt") == 0, "T7 unknown parameter");
	expect(kern_panic_value_check(KERN_PANIC_PARAMETER_ACTION, NULL, 0U) == 0, "T7 NULL empty action");
	expect(kern_panic_value_check(KERN_PANIC_PARAMETER_WAIT, NULL, 0U) == 0, "T7 NULL empty wait");

	/* Only length bytes are read: "halt" out of "halted". */
	block = malloc(4U);
	if (block == NULL)
		abort();
	memcpy(block, halted, 4U);
	expect(kern_panic_value_check(KERN_PANIC_PARAMETER_ACTION, block, 4U) == 1, "T7 length bound");
	free(block);
}

/*
 * T8: the wait.
 */
static void
test_wait_over(void)
{
	/* One kilohertz, ten seconds: 10000 counts. */
	expect(kern_panic_wait_over(0U, 9999U, 1000U, 10U) == 0, "T8 9999");
	expect(kern_panic_wait_over(0U, 10000U, 1000U, 10U) == 1, "T8 10000");
	expect(kern_panic_wait_over(0U, 10001U, 1000U, 10U) == 1, "T8 10001");

	/* A start that is not 0. */
	expect(kern_panic_wait_over(500U, 10499U, 1000U, 10U) == 0, "T8 offset 9999");
	expect(kern_panic_wait_over(500U, 10500U, 1000U, 10U) == 1, "T8 offset 10000");

	/* A counter that wrapped once: 2^64 - (2^64 - 5000) + 5000 = 10000 counts. */
	expect(kern_panic_wait_over(UINT64_MAX - 4999U, 5000U, 1000U, 10U) == 1, "T8 wrap over");
	expect(kern_panic_wait_over(UINT64_MAX - 4999U, 4999U, 1000U, 10U) == 0, "T8 wrap not over");

	/* No counter: the wait cannot be kept, so it is over. */
	expect(kern_panic_wait_over(0U, 0U, 0U, 10U) == 1, "T8 frequency 0");

	/* A wait of no seconds is over at once. */
	expect(kern_panic_wait_over(5U, 5U, 1000U, 0U) == 1, "T8 seconds 0");

	/* The product saturates: the wait needs 2^64 - 1 counts. */
	expect(kern_panic_wait_over(0U, UINT64_MAX - 1U, UINT64_MAX, 3600U) == 0, "T8 saturated not over");
	expect(kern_panic_wait_over(0U, UINT64_MAX, UINT64_MAX, 3600U) == 1, "T8 saturated over");

	/* A product that just fits is not saturated: 2^32 * 3600 < 2^64. */
	expect(kern_panic_wait_over(0U, 4294967296ULL * 3600ULL - 1U, 4294967296ULL, 3600U) == 0, "T8 large not over");
	expect(kern_panic_wait_over(0U, 4294967296ULL * 3600ULL, 4294967296ULL, 3600U) == 1, "T8 large over");
}

/*
 * T9: the countdown.
 */
static void
test_seconds_left(void)
{
	/* One kilohertz, ten seconds, rounded up. */
	expect(kern_panic_seconds_left(0U, 0U, 1000U, 10U) == 10U, "T9 0");
	expect(kern_panic_seconds_left(0U, 1U, 1000U, 10U) == 10U, "T9 1");
	expect(kern_panic_seconds_left(0U, 999U, 1000U, 10U) == 10U, "T9 999");
	expect(kern_panic_seconds_left(0U, 1000U, 1000U, 10U) == 9U, "T9 1000");
	expect(kern_panic_seconds_left(0U, 9001U, 1000U, 10U) == 1U, "T9 9001");
	expect(kern_panic_seconds_left(0U, 9999U, 1000U, 10U) == 1U, "T9 9999");
	expect(kern_panic_seconds_left(0U, 10000U, 1000U, 10U) == 0U, "T9 10000");
	expect(kern_panic_seconds_left(0U, 20000U, 1000U, 10U) == 0U, "T9 20000");
	expect(kern_panic_seconds_left(0U, 0U, 1000U, 0U) == 0U, "T9 seconds 0");
	expect(kern_panic_seconds_left(0U, 5U, 0U, 10U) == 0U, "T9 frequency 0");

	/* A counter far past the end of the wait. */
	expect(kern_panic_seconds_left(0U, UINT64_MAX, 1U, 3600U) == 0U, "T9 far past");

	/* A frequency of 2^64 - 1: one count is no whole second, and the result stays at the wait. */
	expect(kern_panic_seconds_left(0U, 1U, UINT64_MAX, 3600U) == 3600U, "T9 huge frequency");

	/* The saturated wait is over at 2^64 - 1 counts, so nothing is left there. */
	expect(kern_panic_seconds_left(0U, UINT64_MAX, UINT64_MAX, 3600U) == 0U, "T9 saturated over");

	/* Three counts a second, one count gone: two thirds of a second left, rounded up to one. */
	expect(kern_panic_seconds_left(0U, 1U, 3U, 1U) == 1U, "T9 third of a second");

	/* Wrapped start. */
	expect(kern_panic_seconds_left(UINT64_MAX - 999U, 1000U, 1000U, 10U) == 8U, "T9 wrap");
}

/*
 * T10: a nested entry into the panic path.
 */
static void
test_reentry(void)
{
	expect(kern_panic_reentry_step(KERN_PANIC_STAGE_REPORT, 2U) == KERN_PANIC_REENTRY_CONTINUE_QUIET, "T10 report 2");
	expect(kern_panic_reentry_step(KERN_PANIC_STAGE_STOP, 2U) == KERN_PANIC_REENTRY_RESET, "T10 stop 2");
	expect(kern_panic_reentry_step(KERN_PANIC_STAGE_WAIT, 3U) == KERN_PANIC_REENTRY_RESET, "T10 wait 3");
	expect(kern_panic_reentry_step(KERN_PANIC_STAGE_RESET, 2U) == KERN_PANIC_REENTRY_HALT, "T10 reset 2");
	expect(kern_panic_reentry_step(KERN_PANIC_STAGE_HALTING, 2U) == KERN_PANIC_REENTRY_HALT, "T10 halting 2");
	expect(kern_panic_reentry_step(KERN_PANIC_STAGE_NONE, 2U) == KERN_PANIC_REENTRY_HALT, "T10 none 2");
	expect(kern_panic_reentry_step((enum kern_panic_stage)99, 2U) == KERN_PANIC_REENTRY_HALT, "T10 unknown");
	expect(kern_panic_reentry_step(KERN_PANIC_STAGE_REPORT, 4U) == KERN_PANIC_REENTRY_CONTINUE_QUIET, "T10 report 4");
	expect(kern_panic_reentry_step(KERN_PANIC_STAGE_REPORT, 5U) == KERN_PANIC_REENTRY_HALT, "T10 report 5");
	expect(kern_panic_reentry_step(KERN_PANIC_STAGE_STOP, 4U) == KERN_PANIC_REENTRY_RESET, "T10 stop 4");
	expect(kern_panic_reentry_step(KERN_PANIC_STAGE_STOP, 5U) == KERN_PANIC_REENTRY_HALT, "T10 stop 5");
	expect(kern_panic_reentry_step(KERN_PANIC_STAGE_WAIT, 1000U) == KERN_PANIC_REENTRY_HALT, "T10 wait 1000");
	expect(kern_panic_reentry_step(KERN_PANIC_STAGE_HANDED, 2U) == KERN_PANIC_REENTRY_TAKE_BACK, "T10 handed 2");
	expect(kern_panic_reentry_step(KERN_PANIC_STAGE_HANDED, 4U) == KERN_PANIC_REENTRY_TAKE_BACK, "T10 handed 4");
	expect(kern_panic_reentry_step(KERN_PANIC_STAGE_HANDED, 5U) == KERN_PANIC_REENTRY_HALT, "T10 handed 5");
}

/*
 * T11: random lines never break the invariants of the policy.
 */
static void
test_random(void)
{
	static const char *const pieces[] = {
		"panic.action=", "panic.wait=", "panic.test=", "halt",
		"reboot", "123", "0", ",fault", ",fatal", ",hal", " ", "\t", "\r",
		"\n", "x", "=", ",", "99999", "9999999", "panic"
	};
	struct kern_panic_policy policy;
	uint64_t state;
	unsigned iteration;
	size_t count;
	size_t length;
	size_t piece;
	size_t step;
	size_t room;
	char line[96];
	int bad;

	/* A fixed seed, so a failure repeats. */
	state = 0x9e3779b97f4a7c15ULL;
	bad = 0;

	for (iteration = 0U; iteration < 100000U; iteration++) {
		/* Builds a line of up to 64 bytes from pieces and printable bytes. */
		length = 0U;
		count = (size_t)(state >> 60);
		state = state * 6364136223846793005ULL + 1442695040888963407ULL;
		count = (count + (size_t)(state >> 61)) % 12U;
		for (step = 0U; step < count; step++) {
			state = state * 6364136223846793005ULL + 1442695040888963407ULL;
			if (((state >> 33) & 3U) == 0U) {
				if (length < 64U)
					line[length++] = (char)(32U + (unsigned)((state >> 40) % 95U));
				continue;
			}
			piece = (size_t)((state >> 40) % (sizeof(pieces) / sizeof(pieces[0])));
			room = 64U - length;
			if (strlen(pieces[piece]) <= room) {
				memcpy(line + length, pieces[piece], strlen(pieces[piece]));
				length += strlen(pieces[piece]);
			}
		}

		/* The policy must be well formed whatever the line is. */
		(void)read_exact(line, length, &policy);
		if (policy.action != KERN_PANIC_ACTION_REBOOT &&
		    policy.action != KERN_PANIC_ACTION_HALT)
			bad = 1;
		if (policy.wait_seconds > KERN_PANIC_WAIT_MAX_SECONDS)
			bad = 1;
		if (policy.test_kind == KERN_PANIC_TEST_NONE &&
		    policy.test_seconds != 0U)
			bad = 1;
		if (policy.test_kind != KERN_PANIC_TEST_NONE &&
		    (policy.test_seconds < 1U ||
		     policy.test_seconds > KERN_PANIC_TEST_MAX_SECONDS))
			bad = 1;
		if (policy.test_kind != KERN_PANIC_TEST_NONE &&
		    policy.test_kind != KERN_PANIC_TEST_FATAL &&
		    policy.test_kind != KERN_PANIC_TEST_FAULT &&
		    policy.test_kind != KERN_PANIC_TEST_HAL)
			bad = 1;
		if (bad) {
			printf("T11 broke on iteration %u\n", iteration);
			break;
		}
	}

	expect(!bad, "T11 invariants");
}
