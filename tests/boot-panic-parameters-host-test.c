/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of how the common boot parameter parser takes panic.action=,
 * panic.wait= and panic.test=: each is a known name, its value must have
 * the form kern_panic_value_check() accepts or the whole line fails with
 * EINVAL, a second one fails with EEXIST, and the range of a value is not
 * looked at (the panic policy brings it into range).
 * B6 covers the xe driver's xe.native= and xe.mtl=, which take on or off.
 *
 * src/kern/boot.c and src/kern/panic.c are linked as they are built, with
 * --gc-sections so that only what the parser reaches stays and no stub is
 * needed.  The expected results are worked out by hand from the rules of
 * the parameters, not taken from what the code answers.
 *
 * tests/boot-panic-parameters-host-test.sh builds and runs this test and
 * then the mutation check.  The last line is "PASS" or "FAIL".
 */

#include <kern/boot.h>

#include <uapi/errno.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How many checks failed. */
static int failures;

/* How many checks ran. */
static int checks;

static void expect(int condition, const char *what);
static int parse_line(struct kern_boot_parameters *parameters, const char *line);
static void expect_error(const char *line, int error);
static void expect_value(const struct kern_boot_parameters *parameters, enum kern_boot_parameter_key key, const char *value, const char *what);
static void test_accepted(void);
static void test_malformed(void);
static void test_mapping(void);
static void test_twice(void);
static void test_range(void);
static void test_unknown(void);
static void test_xe_words(void);

int
main(void)
{
	test_accepted();
	test_malformed();
	test_mapping();
	test_twice();
	test_range();
	test_unknown();
	test_xe_words();
	printf("%d checks, %d failed\n", checks, failures);
	printf("%s\n", failures == 0 ? "PASS" : "FAIL");
	return failures == 0 ? 0 : 1;
}

/* Counts one check and reports it when it fails. */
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
 * Parses a line held in a heap block of exactly its length plus the NUL,
 * so that the address sanitizer reports a read past the terminator.
 */
static int
parse_line(
	struct kern_boot_parameters *parameters,
	const char *line)
{
	size_t length;
	char *copy;
	int error;

	length = strlen(line) + 1U;
	copy = malloc(length);
	if (copy == NULL) {
		printf("FAIL: out of memory\n");
		exit(2);
	}
	memcpy(copy, line, length);
	error = kern_boot_parameters_parse(parameters, copy, length);
	free(copy);
	return error;
}

/* Parses a line and expects exactly one error from it. */
static void
expect_error(
	const char *line,
	int error)
{
	static struct kern_boot_parameters parameters;
	char what[160];
	int result;

	result = parse_line(&parameters, line);
	snprintf(what, sizeof(what), "\"%s\" gives %d (got %d)", line, error, result);
	expect(result == error, what);
}

/* Expects one parameter of a parsed record to hold a value (NULL for absent). */
static void
expect_value(
	const struct kern_boot_parameters *parameters,
	enum kern_boot_parameter_key key,
	const char *value,
	const char *what)
{
	const char *got;

	got = kern_boot_parameters_value(parameters, key);
	if (value == NULL)
		expect(got == NULL, what);
	else
		expect(got != NULL && strcmp(got, value) == 0, what);
}

/* B1: well-formed values are accepted and kept. */
static void
test_accepted(void)
{
	static struct kern_boot_parameters parameters;
	int error;

	error = parse_line(&parameters, "panic.action=halt panic.wait=5 panic.test=60,fault");
	expect(error == 0, "B1 all three together parse");
	expect_value(&parameters, KERN_BOOT_PARAMETER_PANIC_ACTION, "halt", "B1 action value");
	expect_value(&parameters, KERN_BOOT_PARAMETER_PANIC_WAIT, "5", "B1 wait value");
	expect_value(&parameters, KERN_BOOT_PARAMETER_PANIC_TEST, "60,fault", "B1 test value");

	error = parse_line(&parameters, "panic.action=reboot");
	expect(error == 0, "B1 action=reboot parses");
	expect_value(&parameters, KERN_BOOT_PARAMETER_PANIC_ACTION, "reboot", "B1 reboot value");
	expect_value(&parameters, KERN_BOOT_PARAMETER_PANIC_WAIT, NULL, "B1 wait absent");
	expect_value(&parameters, KERN_BOOT_PARAMETER_PANIC_TEST, NULL, "B1 test absent");

	error = parse_line(&parameters, "panic.wait=0");
	expect(error == 0, "B1 wait=0 parses");
	expect_value(&parameters, KERN_BOOT_PARAMETER_PANIC_WAIT, "0", "B1 wait 0 value");

	error = parse_line(&parameters, "panic.test=1 panic.wait=123456");
	expect(error == 0, "B1 test=1 and a six-digit wait parse");
	expect_value(&parameters, KERN_BOOT_PARAMETER_PANIC_TEST, "1", "B1 test 1 value");
	expect_value(&parameters, KERN_BOOT_PARAMETER_PANIC_WAIT, "123456", "B1 wait 123456 value");

	error = parse_line(&parameters, "panic.test=60,fatal");
	expect(error == 0, "B1 test=60,fatal parses");
	expect_value(&parameters, KERN_BOOT_PARAMETER_PANIC_TEST, "60,fatal", "B1 test fatal value");

	error = parse_line(&parameters, "panic.test=60,hal");
	expect(error == 0, "B1 test=60,hal parses");
	expect_value(&parameters, KERN_BOOT_PARAMETER_PANIC_TEST, "60,hal", "B1 test hal value");

	error = parse_line(&parameters, "rootpart=PARTLABEL=x panic.action=halt kmsg=quiet");
	expect(error == 0, "B1 among other parameters parses");
	expect_value(&parameters, KERN_BOOT_PARAMETER_PANIC_ACTION, "halt", "B1 action among others");
	expect_value(&parameters, KERN_BOOT_PARAMETER_KMSG, "quiet", "B1 kmsg kept");
}

/* B2: a value of a wrong form fails the whole line with EINVAL. */
static void
test_malformed(void)
{
	expect_error("panic.action=x", EINVAL);
	expect_error("panic.action=Halt", EINVAL);
	expect_error("panic.action=halted", EINVAL);
	expect_error("panic.action=", EINVAL);
	expect_error("panic.wait=1a", EINVAL);
	expect_error("panic.wait=-1", EINVAL);
	expect_error("panic.wait=1234567", EINVAL);
	expect_error("panic.wait=", EINVAL);
	expect_error("panic.test=60,", EINVAL);
	expect_error("panic.test=,fault", EINVAL);
	expect_error("panic.test=60,oops", EINVAL);
	expect_error("panic.test=60,fault,x", EINVAL);
	expect_error("panic.test=60,HAL", EINVAL);
	expect_error("panic.test=60,halt", EINVAL);
	expect_error("panic.test=x", EINVAL);
	expect_error("panic.test=", EINVAL);
	expect_error("kmsg=quiet panic.action=x", EINVAL);
	expect_error("panic.action=x kmsg=quiet", EINVAL);
}

/* The form of each value is the form of its own parameter, not another's. */
static void
test_mapping(void)
{
	expect_error("panic.action=5", EINVAL);
	expect_error("panic.action=60,fault", EINVAL);
	expect_error("panic.wait=halt", EINVAL);
	expect_error("panic.wait=5,fault", EINVAL);
	expect_error("panic.test=halt", EINVAL);
	expect_error("panic.test=reboot", EINVAL);
}

/* B3: a second occurrence of any of the names fails with EEXIST. */
static void
test_twice(void)
{
	expect_error("panic.action=halt panic.action=reboot", EEXIST);
	expect_error("panic.wait=5 panic.wait=6", EEXIST);
	expect_error("panic.test=5 panic.test=6", EEXIST);
	expect_error("panic.wait=5 panic.action=halt panic.wait=5", EEXIST);
}

/* B4: the range of a value is not the parser's concern. */
static void
test_range(void)
{
	static struct kern_boot_parameters parameters;
	int error;

	error = parse_line(&parameters, "panic.wait=9999");
	expect(error == 0, "B4 wait above an hour parses");
	expect_value(&parameters, KERN_BOOT_PARAMETER_PANIC_WAIT, "9999", "B4 wait kept");
	error = parse_line(&parameters, "panic.test=999999");
	expect(error == 0, "B4 test above a day parses");
	expect_value(&parameters, KERN_BOOT_PARAMETER_PANIC_TEST, "999999", "B4 test kept");
	error = parse_line(&parameters, "panic.test=0");
	expect(error == 0, "B4 test=0 parses");
}

/* B5: a name that is not a parameter of the kernel is counted and passed over. */
static void
test_unknown(void)
{
	static struct kern_boot_parameters parameters;
	int error;

	error = parse_line(&parameters, "panic=10");
	expect(error == 0, "B5 panic=10 parses");
	expect(parameters.unknown_count == 1U, "B5 panic=10 is one unknown name");
	expect_value(&parameters, KERN_BOOT_PARAMETER_PANIC_ACTION, NULL, "B5 action absent");
	expect_value(&parameters, KERN_BOOT_PARAMETER_PANIC_WAIT, NULL, "B5 wait absent");
	expect_value(&parameters, KERN_BOOT_PARAMETER_PANIC_TEST, NULL, "B5 test absent");

	error = parse_line(&parameters, "panic.actionx=bogus panic.waitt=bogus xpanic.test=bogus");
	expect(error == 0, "B5 names that only look like the parameters parse");
	expect(parameters.unknown_count == 3U, "B5 three unknown names");
	expect_value(&parameters, KERN_BOOT_PARAMETER_PANIC_ACTION, NULL, "B5 lookalike is not action");
	expect_value(&parameters, KERN_BOOT_PARAMETER_PANIC_WAIT, NULL, "B5 lookalike is not wait");
	expect_value(&parameters, KERN_BOOT_PARAMETER_PANIC_TEST, NULL, "B5 lookalike is not test");
}

/* B6: the xe driver's xe.native= and xe.mtl= take on or off, and nothing else. */
static void
test_xe_words(void)
{
	static struct kern_boot_parameters parameters;
	int error;

	error = parse_line(&parameters, "xe.native=off xe.mtl=off");
	expect(error == 0, "B6 both off parse");
	expect_value(&parameters, KERN_BOOT_PARAMETER_XE_NATIVE, "off", "B6 native off value");
	expect_value(&parameters, KERN_BOOT_PARAMETER_XE_MTL, "off", "B6 mtl off value");

	error = parse_line(&parameters, "xe.native=on");
	expect(error == 0, "B6 native on parses");
	expect_value(&parameters, KERN_BOOT_PARAMETER_XE_NATIVE, "on", "B6 native on value");
	expect_value(&parameters, KERN_BOOT_PARAMETER_XE_MTL, NULL, "B6 mtl absent");

	error = parse_line(&parameters, "xe.mtl=on xe.start=manual");
	expect(error == 0, "B6 mtl on beside xe.start parses");
	expect_value(&parameters, KERN_BOOT_PARAMETER_XE_MTL, "on", "B6 mtl on value");
	expect_value(&parameters, KERN_BOOT_PARAMETER_XE_START, "manual", "B6 xe.start kept");
	expect_value(&parameters, KERN_BOOT_PARAMETER_XE_NATIVE, NULL, "B6 native absent");

	expect_error("xe.native=Off", EINVAL);
	expect_error("xe.native=", EINVAL);
	expect_error("xe.native=no", EINVAL);
	expect_error("xe.mtl=no", EINVAL);
	expect_error("xe.mtl=1", EINVAL);
	expect_error("xe.mtl=", EINVAL);
	expect_error("xe.mtl=off xe.mtl=on", EEXIST);
	expect_error("xe.native=on xe.native=off", EEXIST);

	error = parse_line(&parameters, "xe.mtlx=off xe.nativ=off");
	expect(error == 0, "B6 lookalike names parse");
	expect(parameters.unknown_count == 2U, "B6 two unknown names");
	expect_value(&parameters, KERN_BOOT_PARAMETER_XE_NATIVE, NULL, "B6 lookalike is not native");
	expect_value(&parameters, KERN_BOOT_PARAMETER_XE_MTL, NULL, "B6 lookalike is not mtl");
}
