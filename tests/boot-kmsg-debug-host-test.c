/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of how the boot parameters take kmsg.debug= and of the reader of
 * a name=value token before the line is parsed.
 *
 * kmsg.debug= is a known name whose value is a list of class names: 1 to 63
 * bytes, names of 1 to 15 lower case letters and digits separated by single
 * commas.  The parse looks at that form only: a name the log does not know
 * is accepted (the log leaves it out later), and a value of another form
 * stops the boot with EINVAL, as every other parameter does.  A second
 * kmsg.debug= is EEXIST.  kern_boot_parameters_token_value() finds the value
 * of the first token with a name, whole, before the line is parsed.
 *
 * src/kern/boot.c and src/kern/panic.c are linked as they are built, with
 * --gc-sections so that only what the parser reaches stays and no stub is
 * needed.  The expected results are worked out by hand from the rules of the
 * parameter, not taken from what the code answers.
 *
 * tests/boot-kmsg-debug-host-test.sh builds and runs this test.  The last
 * line is "boot-kmsg-debug-host-test: PASS" or "boot-kmsg-debug-host-test:
 * FAIL".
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
static void expect_value_is(const char *line, const char *name, const char *value, size_t length);
static void test_parse(void);
static void test_unknown_name(void);
static void test_token_value(void);
static void test_token_value_bounds(void);

int
main(void)
{
	test_parse();
	test_unknown_name();
	test_token_value();
	test_token_value_bounds();
	printf("%d checks, %d failed\n", checks, failures);
	printf("boot-kmsg-debug-host-test: %s\n", failures == 0 ? "PASS" : "FAIL");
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
	char what[200];
	int result;

	result = parse_line(&parameters, line);
	snprintf(what, sizeof(what), "\"%s\" gives %d (got %d)", line, error, result);
	expect(result == error, what);
}

/*
 * Reads the value of a name from a line before it is parsed, and expects it
 * (NULL for none) with its length.
 */
static void
expect_value_is(
	const char *line,
	const char *name,
	const char *value,
	size_t length)
{
	const char *got;
	size_t got_length;
	char what[200];

	got_length = 99;
	got = kern_boot_parameters_token_value(line, name, &got_length);
	snprintf(what, sizeof(what), "value of %s in \"%s\"", name, line);
	if (value == NULL) {
		expect(got == NULL, what);
		expect(got_length == 0U, what);
		return;
	}
	expect(got != NULL, what);
	if (got != NULL) {
		expect(got_length == length, what);
		expect(got_length == length && memcmp(got, value, length) == 0, what);
	}
}

/* The parse: the form of the value, the length bounds, a second one. */
static void
test_parse(void)
{
	static struct kern_boot_parameters parameters;
	char line[256];
	const char *got;
	int error;

	/* The forms that are accepted, and the value that is kept. */
	error = parse_line(&parameters, "kmsg.debug=i915");
	expect(error == 0, "kmsg.debug=i915 is accepted");
	got = kern_boot_parameters_value(&parameters, KERN_BOOT_PARAMETER_KMSG_DEBUG);
	expect(got != NULL && strcmp(got, "i915") == 0, "kmsg.debug=i915 keeps i915");
	expect_error("kmsg.debug=gpu,xe", 0);
	expect_error("kmsg.debug=off", 0);
	expect_error("kmsg.debug=a1b2", 0);
	expect_error("kmsg=quiet kmsg.debug=xe", 0);
	expect_error("kmsg.debug=xe kmsg=console", 0);

	/* The log leaves a name it does not know out; the parse does not look at that. */
	expect_error("kmsg.debug=nosuch", 0);

	/* No value is the rule every known name has. */
	expect_error("kmsg.debug=", EINVAL);

	/* Upper case, an empty name and another character are refused. */
	expect_error("kmsg.debug=GPU", EINVAL);
	expect_error("kmsg.debug=a,,b", EINVAL);
	expect_error("kmsg.debug=,a", EINVAL);
	expect_error("kmsg.debug=a,", EINVAL);
	expect_error("kmsg.debug=a-b", EINVAL);
	expect_error("kmsg.debug=a_b", EINVAL);
	expect_error("kmsg.debug=a.b", EINVAL);
	expect_error("kmsg.debug=a=b", EINVAL);

	/* A name of 15 bytes is the longest; 16 is refused. */
	expect_error("kmsg.debug=abcdefghijklmno", 0);
	expect_error("kmsg.debug=abcdefghijklmnop", EINVAL);

	/* The value is at most 63 bytes: four names of 15 and three commas. */
	snprintf(line, sizeof(line), "kmsg.debug=%s,%s,%s,%s",
	    "abcdefghijklmno", "abcdefghijklmno", "abcdefghijklmno", "abcdefghijklmno");
	expect(strlen(line) == strlen("kmsg.debug=") + 63U, "the long value is 63 bytes");
	expect_error(line, 0);

	/* One more byte (a fifth name) makes 64 bytes and is refused. */
	snprintf(line, sizeof(line), "kmsg.debug=%s,%s,%s,%s",
	    "abcdefghijklmno", "abcdefghijklmno", "abcdefghijklmno", "abcdefghijklmn");
	snprintf(line + strlen(line), sizeof(line) - strlen(line), ",a");
	expect(strlen(line) == strlen("kmsg.debug=") + 64U, "the too long value is 64 bytes");
	expect_error(line, EINVAL);

	/* A second one is refused as any known name is. */
	expect_error("kmsg.debug=xe kmsg.debug=i915", EEXIST);
}

/* A name that is only like kmsg.debug is not it. */
static void
test_unknown_name(void)
{
	static struct kern_boot_parameters parameters;
	int error;

	error = parse_line(&parameters, "kmsg.debugx=1");
	expect(error == 0, "kmsg.debugx=1 is accepted");
	expect(kern_boot_parameters_unknown_count(&parameters) == 1U, "kmsg.debugx is an unknown name");
	expect(kern_boot_parameters_value(&parameters, KERN_BOOT_PARAMETER_KMSG_DEBUG) == NULL, "kmsg.debugx is not kmsg.debug");

	/* HAL-owned parameters are recognized and passed over without checking values. */
	error = parse_line(&parameters, "cpus=1 amd64.nmi-test=5,2 vf2.fb=nocache");
	expect(error == 0, "cpus, amd64.nmi-test, and vf2.fb are accepted");
	expect(kern_boot_parameters_unknown_count(&parameters) == 0U, "HAL parameters are not counted as unknown");

	error = parse_line(&parameters, "cpus=1 amd64.nmi-test= vf2.fb= bogus=1");
	expect(error == 0, "HAL parameters with empty values and a trailing unknown are accepted");
	expect(kern_boot_parameters_unknown_count(&parameters) == 1U, "only the truly unknown parameter is counted");
	expect(kern_boot_parameters_unknown_name(&parameters, NULL) != NULL &&
	    strcmp(kern_boot_parameters_unknown_name(&parameters, NULL), "bogus") == 0,
	    "first unknown name is bogus, not cpus");
}

/* The value of a token, found before the line is parsed. */
static void
test_token_value(void)
{
	const char *got;
	size_t length;

	/* The value between the other tokens. */
	expect_value_is("a=1 kmsg.debug=xe b=2", "kmsg.debug", "xe", 2);

	/* A longer name is not the name. */
	expect_value_is("kmsg.debugger=1", "kmsg.debug", NULL, 0);

	/* The name kmsg is not kmsg.debug, and kmsg.debug is not kmsg. */
	expect_value_is("kmsg=quiet", "kmsg", "quiet", 5);
	expect_value_is("kmsg=quiet", "kmsg.debug", NULL, 0);
	expect_value_is("kmsg.debug=xe", "kmsg", NULL, 0);

	/* A token without an equals sign has no value. */
	expect_value_is("kmsg", "kmsg", NULL, 0);
	expect_value_is("kmsg.debug", "kmsg.debug", NULL, 0);

	/* An empty value is a value of no bytes. */
	got = kern_boot_parameters_token_value("kmsg.debug=", "kmsg.debug", &length);
	expect(got != NULL, "kmsg.debug= has an empty value");
	expect(length == 0U, "the empty value has no bytes");
	got = kern_boot_parameters_token_value("kmsg.debug= b=2", "kmsg.debug", &length);
	expect(got != NULL && length == 0U, "an empty value ends at the separator");

	/* The first token with the name gives the value. */
	expect_value_is("kmsg.debug=xe kmsg.debug=i915", "kmsg.debug", "xe", 2);

	/* The tokens are separated as the parser separates them. */
	expect_value_is("a=1\tkmsg.debug=xe\nb=2", "kmsg.debug", "xe", 2);

	/* The value stops at the first separator, and may hold an equals sign. */
	expect_value_is("x=a=b y", "x", "a=b", 3);

	/* No string has no value. */
	got = kern_boot_parameters_token_value(NULL, "kmsg.debug", &length);
	expect(got == NULL, "no text has no value");
	expect(length == 0U, "no text has a length of 0");
}

/* The reader never goes past the storage size of a line. */
static void
test_token_value_bounds(void)
{
	char *block;
	const char *got;
	size_t length;
	size_t at;

	/*
	 * A line with no terminator that fills the storage: the token
	 * "kmsg.debug=" begins 12 bytes before the end, so its equals sign is
	 * the eleventh and one byte of value is the last.  The address
	 * sanitizer sees a read past the block.
	 */
	block = malloc(KERN_BOOT_PARAMETERS_STORAGE_SIZE);
	if (block == NULL) {
		printf("FAIL: out of memory\n");
		exit(2);
	}
	for (at = 0; at < KERN_BOOT_PARAMETERS_STORAGE_SIZE; at++)
		block[at] = 'x';
	block[KERN_BOOT_PARAMETERS_STORAGE_SIZE - 13U] = ' ';
	memcpy(block + KERN_BOOT_PARAMETERS_STORAGE_SIZE - 12U, "kmsg.debug=", 11U);
	got = kern_boot_parameters_token_value(block, "kmsg.debug", &length);
	expect(got == block + KERN_BOOT_PARAMETERS_STORAGE_SIZE - 1U, "the value is the last byte of the storage");
	expect(length == 1U, "the value stops at the storage size");

	/* The token ends exactly at the storage size with an empty value. */
	block[KERN_BOOT_PARAMETERS_STORAGE_SIZE - 1U] = ' ';
	got = kern_boot_parameters_token_value(block, "kmsg.debug", &length);
	expect(got == block + KERN_BOOT_PARAMETERS_STORAGE_SIZE - 1U, "the empty value follows the equals sign");
	expect(length == 0U, "the empty value has no bytes at the storage size");

	/* A token that begins past the storage size is not read. */
	memset(block, 'x', KERN_BOOT_PARAMETERS_STORAGE_SIZE);
	got = kern_boot_parameters_token_value(block, "kmsg.debug", &length);
	expect(got == NULL, "a line of one long token with no equals sign has no value");
	free(block);
}
