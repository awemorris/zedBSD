/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the sigqueue value path on the host: the word the C library passes,
 * the value the kernel stores and the si_value a handler reads.
 *
 * The system calls themselves are not run.  On this machine the value
 * survives even with the old numeric conversion, so a pass here shows only
 * that the byte-wise path keeps the value on little endian and 64-bit
 * machines.  tests/sigqueue-value-cross-check.sh compiles the same path for
 * the big endian machines that the old conversion broke.
 *
 * Build and run from the top of the tree (add -m32 for a 32-bit run):
 *   cc -std=c99 -O2 -Wall -Wextra -Werror -ffreestanding -fno-builtin \
 *      -nostdinc -isystem include/libc -Iinclude -Isrc/libc \
 *      -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 \
 *      tests/sigqueue-value-host-test.c \
 *      -o build/tmp/sigqueue-value-host-test
 *   build/tmp/sigqueue-value-host-test
 */

#include "sigqueue-value-core.h"
#include <stdio.h>
#include <string.h>

/* A value is held in the first bytes of the union, and the union is eight bytes. */
_Static_assert(offsetof(union sigval, sival_ptr) == 0, "sival_ptr is at the start");
_Static_assert(offsetof(union sigval, sival_int) == 0, "sival_int is at the start");
_Static_assert(sizeof(union sigval) == 8, "union sigval is eight bytes");

/* How many checks ran and how many failed. */
static int total;
static int failed;

/* Forward declarations of the static functions. */
static void check_int(int32_t sent_value, const char *what);
static void check_pointer(void *sent_value, const char *what);

/* Runs every check and reports the outcome as the last line. */
int
main(void)
{
	/* The value of the kernel's test pattern, then the edges of the range. */
	check_int(0x11223344, "pattern");
	check_int(-1, "minus one");
	check_int(0, "zero");
	check_int(INT32_MIN, "int minimum");
	check_int(INT32_MAX, "int maximum");

	/* A pointer value, and the null pointer. */
	check_pointer((void *)(uintptr_t)0x55667788U, "pointer");
	check_pointer((void *)0, "null pointer");
	check_pointer((void *)&total, "address of a variable");

	printf("%d of %d checks passed\n", total - failed, total);
	if (failed != 0)
		return 1;
	return 0;
}

/* Sends an int through the path and checks sival_int arrives unchanged. */
static void
check_int(
	int32_t sent_value,
	const char *what)
{
	union sigval sent;
	union sigval received;

	/* The sender stores its int and leaves the rest of the union alone. */
	memset(&sent, 0xa5, sizeof(sent));
	sent.sival_int = sent_value;

	received = sigqueue_value_received(sent);

	total++;
	if (received.sival_int != sent_value) {
		failed++;
		printf("FAIL %s: sent %ld got %ld\n", what, (long)sent_value, (long)received.sival_int);
	}
}

/* Sends a pointer through the path and checks sival_ptr arrives unchanged. */
static void
check_pointer(
	void *sent_value,
	const char *what)
{
	union sigval sent;
	union sigval received;

	/* The sender stores its pointer and leaves the rest of the union alone. */
	memset(&sent, 0xa5, sizeof(sent));
	sent.sival_ptr = sent_value;

	received = sigqueue_value_received(sent);

	total++;
	if (received.sival_ptr != sent_value) {
		failed++;
		printf("FAIL %s: sent %p got %p\n", what, sent_value, received.sival_ptr);
	}
}
