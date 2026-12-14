/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the message queue wrapper's pure helpers on the host.
 *
 * It checks how a SIGEV_THREAD registration's token is built and taken apart,
 * when a token is recognized as the current one, and the conversion between
 * the public and the kernel's queue attributes.  Every expected value is
 * derived by hand from the token layout: the generation in bits 16 to 31, the
 * slot plus one in bits 8 to 15, and nothing else.
 *
 * Build and run from the top of the tree:
 *   cc -std=c99 -O2 -Wall -Wextra -Werror -Iinclude -Isrc/libc \
 *      src/libc/mqueue-token.c tests/posix-mq-libc-host-test.c \
 *      -o build/tmp/posix-mq-libc-host-test
 *   build/tmp/posix-mq-libc-host-test
 */

#include <fcntl.h>
#include <mqueue.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "mqueue-token.h"

/*
 * The number of checks made and the number that failed.
 *
 * Every check adds to the first; a check that does not hold also adds to
 * the second.  main reports both at the end.
 */
static unsigned test_total;
static unsigned test_failures;

static void test_expect(int condition, const char *what);
static void test_token(void);
static void test_token_invalid(void);
static void test_token_matches(void);
static void test_attr(void);

/*
 * Runs every check and reports the outcome.
 */
int
main(
	void)
{
	/* Runs each group of checks. */
	test_token();
	test_token_invalid();
	test_token_matches();
	test_attr();

	/* Reports the failed checks. */
	if (test_failures != 0U) {
		printf("posix-mq-libc-host-test: FAIL %u/%u\n", test_failures, test_total);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("posix-mq-libc-host-test: PASS %u\n", test_total);
	return 0;
}

/* Counts a check and names it when it did not hold. */
static void
test_expect(
	int condition,
	const char *what)
{
	/* Counts the check. */
	test_total++;

	/* A check that holds needs no report. */
	if (condition)
		return;

	/* Names the failed check. */
	printf("FAIL: %s\n", what);
	test_failures++;
}

/* Checks that a token is built from its slot and generation and taken apart again. */
static void
test_token(
	void)
{
	uint32_t token;
	unsigned slot;
	uint32_t generation;
	int error;

	/* Slot 0 in generation 1: generation 1 above bit 16, slot byte 1. */
	token = __mq_token_make(0U, 1U);
	test_expect(token == 0x00010100U, "token(slot 0, generation 1) is 0x00010100");
	slot = 99U;
	generation = 99U;
	error = __mq_token_split(token, &slot, &generation);
	test_expect(error == 0, "token(0, 1) splits");
	test_expect(slot == 0U, "token(0, 1): slot 0");
	test_expect(generation == 1U, "token(0, 1): generation 1");

	/* The last slot in the last generation: slot byte 64 is 0x40. */
	token = __mq_token_make(63U, 0xffffU);
	test_expect(token == 0xffff4000U, "token(slot 63, generation 0xffff) is 0xffff4000");
	slot = 99U;
	generation = 99U;
	error = __mq_token_split(token, &slot, &generation);
	test_expect(error == 0, "token(63, 0xffff) splits");
	test_expect(slot == 63U, "token(63, 0xffff): slot 63");
	test_expect(generation == 0xffffU, "token(63, 0xffff): generation 0xffff");

	/* Generation 0 is a valid generation: only the slot byte is non-zero. */
	token = __mq_token_make(2U, 0U);
	test_expect(token == 0x00000300U, "token(slot 2, generation 0) is 0x00000300");
	slot = 99U;
	generation = 99U;
	error = __mq_token_split(token, &slot, &generation);
	test_expect(error == 0, "token(2, 0) splits");
	test_expect(slot == 2U && generation == 0U, "token(2, 0): slot 2, generation 0");
}

/* Checks that a value the library never made is refused. */
static void
test_token_invalid(
	void)
{
	unsigned slot;
	uint32_t generation;
	int error;

	/* Zero is no token. */
	error = __mq_token_split(0U, &slot, &generation);
	test_expect(error != 0, "0 is no token");

	/* A slot byte of 0 names no slot even with a generation. */
	error = __mq_token_split(0x00010000U, &slot, &generation);
	test_expect(error != 0, "slot byte 0 is no token");

	/* A slot byte above the table's size (64) names no slot. */
	error = __mq_token_split(0x00014100U, &slot, &generation);
	test_expect(error != 0, "slot byte 65 is no token");

	/* A low byte is never set in a token. */
	error = __mq_token_split(0x00010101U, &slot, &generation);
	test_expect(error != 0, "a non-zero low byte is no token");

	/* A bit above bit 31 is never set in a token. */
	error = __mq_token_split(((uint64_t)1U << 32) | 0x00010100U, &slot, &generation);
	test_expect(error != 0, "a bit above bit 31 is no token");
}

/* Checks that a token matches only the slot and the generation it was made for. */
static void
test_token_matches(
	void)
{
	uint32_t token;

	/* A token made for slot 5 in generation 7. */
	token = __mq_token_make(5U, 7U);
	test_expect(__mq_token_matches(token, 5U, 7U) == 1, "the token matches its own slot and generation");

	/* The slot was released and reused: its generation moved on. */
	test_expect(__mq_token_matches(token, 5U, 8U) == 0, "a token of an older generation does not match");

	/* Another slot is not the token's. */
	test_expect(__mq_token_matches(token, 6U, 7U) == 0, "a token of another slot does not match");

	/* A value that is no token never matches. */
	test_expect(__mq_token_matches(0U, 0U, 0U) == 0, "0 matches nothing");
}

/* Checks that the attributes keep each field through both conversions. */
static void
test_attr(
	void)
{
	struct mq_attr attribute;
	struct mq_attr result;
	struct kern_posix_mq_attr kernel_attribute;

	/* The public attributes carry four different values. */
	memset(&attribute, 0, sizeof(attribute));
	attribute.mq_flags = O_NONBLOCK;
	attribute.mq_maxmsg = 10;
	attribute.mq_msgsize = 8192;
	attribute.mq_curmsgs = 3;

	/* Each field lands in the field of the same meaning. */
	memset(&kernel_attribute, 0, sizeof(kernel_attribute));
	__mq_attr_to_kernel(&attribute, &kernel_attribute);
	test_expect(kernel_attribute.flags == (int64_t)O_NONBLOCK, "to kernel: flags");
	test_expect(kernel_attribute.maxmsg == 10, "to kernel: maxmsg");
	test_expect(kernel_attribute.msgsize == 8192, "to kernel: msgsize");
	test_expect(kernel_attribute.curmsgs == 3, "to kernel: curmsgs");

	/* The kernel's four different values come back in the same order. */
	kernel_attribute.flags = 0;
	kernel_attribute.maxmsg = 1024;
	kernel_attribute.msgsize = 65536;
	kernel_attribute.curmsgs = 7;
	memset(&result, 0, sizeof(result));
	__mq_attr_from_kernel(&kernel_attribute, &result);
	test_expect(result.mq_flags == 0, "from kernel: flags");
	test_expect(result.mq_maxmsg == 1024, "from kernel: maxmsg");
	test_expect(result.mq_msgsize == 65536, "from kernel: msgsize");
	test_expect(result.mq_curmsgs == 7, "from kernel: curmsgs");
}
