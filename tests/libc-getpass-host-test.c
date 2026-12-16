/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks what getpass hands to readpassphrase and what it returns.  The
 * reader is a stand-in that records its arguments; src/libc/getpass.c is
 * built with its public name and the reader's changed, so that the host's own
 * C library is left alone.
 *
 * Build and run from the top of the tree:
 *   cc -std=gnu11 -O2 -Wall -Wextra -Werror -fno-builtin -nostdinc \
 *      -isystem include/libc -Iinclude -I. -Dgetpass=zed_getpass \
 *      -Dreadpassphrase=stub_readpassphrase \
 *      -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 \
 *      src/libc/getpass.c tests/libc-getpass-host-test.c \
 *      -o build/tmp/libc-getpass-host-test
 *   build/tmp/libc-getpass-host-test
 */

#include <readpassphrase.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* What the stand-in saw in its latest call, and what it answers. */
static const char *seen_prompt;
static char *seen_buffer;
static size_t seen_size;
static int seen_flags;
static int calls;
static char *answer_override;
static int answer_null;
static char answer_area[8];

/* How many checks ran and how many failed. */
static int total;
static int failed;

static void check_int(long long got, long long expected, const char *what);
static void check_ptr(const void *got, const void *expected, const char *what);

char *
stub_readpassphrase(const char *prompt, char *buffer, size_t size, int flags)
{
	seen_prompt = prompt;
	seen_buffer = buffer;
	seen_size = size;
	seen_flags = flags;
	calls++;
	if (answer_null)
		return NULL;
	if (answer_override != NULL)
		return answer_override;
	return buffer;
}

static void
check_int(long long got, long long expected, const char *what)
{
	total++;
	if (got != expected) {
		failed++;
		printf("FAIL: %s: got %lld, expected %lld\n", what, got, expected);
	}
}

static void
check_ptr(const void *got, const void *expected, const char *what)
{
	total++;
	if (got != expected) {
		failed++;
		printf("FAIL: %s: got %p, expected %p\n", what, got, expected);
	}
}

int
main(void)
{
	static const char prompt[] = "Password:";
	char *first;
	char *second;

	first = getpass(prompt);
	check_int(calls, 1, "the reader is called once");
	check_ptr(seen_prompt, prompt, "the prompt is passed as it is");
	check_int((long long)seen_size, 129, "the buffer holds 128 characters and a NUL");
	check_int(seen_flags, RPP_ECHO_OFF, "echo is off");
	check_int(RPP_ECHO_OFF, 0, "RPP_ECHO_OFF is zero");
	check_ptr(first, seen_buffer, "the result is the reader's buffer");
	check_int(first != NULL, 1, "the buffer is not null");

	second = getpass("Again:");
	check_int(calls, 2, "the reader is called again");
	check_int(strcmp(seen_prompt, "Again:"), 0, "the second prompt is passed");
	check_ptr(second, first, "both calls use the same area");

	getpass(NULL);
	check_ptr(seen_prompt, NULL, "a null prompt stays null");

	answer_override = answer_area;
	check_ptr(getpass("x"), answer_area, "the reader's answer is returned");
	answer_override = NULL;

	answer_null = 1;
	check_ptr(getpass("x"), NULL, "a failed read gives a null pointer");
	answer_null = 0;

	printf("%d checks, %d failed\n", total, failed);
	return failed != 0;
}
