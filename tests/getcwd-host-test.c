/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of getcwd (BUG-802).
 *
 * getcwd of src/libc/posix.c is cut out of that file and compiled here with
 * call() replaced by a stand-in of the kernel's sys_getcwd_call: it renders
 * the host's current directory, fails with ERANGE when the buffer is too
 * small or EFAULT for a null buffer (call() sets errno and returns -1), and
 * on success returns the buffer.  malloc, realloc and free are counted, so
 * the test also checks that no allocation is left behind.
 *
 * The test checks: a failure returns NULL (it used to return (char *)-1);
 * getcwd(NULL, 0) and getcwd(NULL, n) allocate a buffer that holds the path;
 * a size of 0 for a caller's buffer is EINVAL; a caller's buffer is
 * returned as it is; ERANGE when the buffer is too small; nothing leaks when
 * the kernel fails.
 *
 * Build and run with tests/getcwd-host-test.sh.
 */

#define _XOPEN_SOURCE 700

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define KERN_SYS_getcwd 1

/* How many checks failed, and how many allocations are live. */
static int failures;
static long live;

static __attribute__((unused)) void *
counted_malloc(size_t size)
{
	void *pointer;

	pointer = (malloc)(size);
	if (pointer != NULL)
		live++;
	return pointer;
}

static __attribute__((unused)) void *
counted_realloc(void *pointer, size_t size)
{
	return (realloc)(pointer, size);
}

static void
counted_free(void *pointer)
{
	if (pointer != NULL)
		live--;
	(free)(pointer);
}

/* The stand-in of the kernel's getcwd(2). */
static intptr_t
call(uint32_t number, uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3,
     uintptr_t a4, uintptr_t a5)
{
	char path[PATH_MAX + 1];
	size_t length;

	(void)number;
	(void)a2;
	(void)a3;
	(void)a4;
	(void)a5;
	if (getcwd(path, sizeof(path)) == NULL) {
		errno = EINVAL;
		return -1;
	}
	length = strlen(path) + 1U;
	if (length > a1) {
		errno = ERANGE;
		return -1;
	}
	if (a0 == 0) {
		errno = EFAULT;
		return -1;
	}
	memcpy((void *)a0, path, length);
	return (intptr_t)a0;
}

#define malloc counted_malloc
#define realloc counted_realloc
#define free counted_free
#define getcwd zed_getcwd
#include GETCWD_BODY

#undef getcwd
#undef malloc
#undef realloc
#undef free

static void
check(int condition, const char *what)
{
	if (!condition) {
		(void)printf("FAIL: %s\n", what);
		failures++;
	}
}

int
main(void)
{
	char expected[PATH_MAX + 1];
	char directory[] = "build-getcwd-XXXXXX";
	char small[8];
	char big[PATH_MAX];
	char *result;
	char *made;
	long before;

	/* Moves to a directory whose path is longer than 8 bytes. */
	check(getcwd(expected, sizeof(expected)) != NULL, "setup: cwd");
	check(mkdtemp(directory) != NULL, "setup: mkdtemp");
	check(chdir(directory) == 0, "setup: chdir");
	check(getcwd(expected, sizeof(expected)) != NULL, "setup: cwd 2");
	check(strlen(expected) > sizeof(small), "setup: path longer than 8");

	/* 1. getcwd(NULL, 0) allocates a buffer that holds the path. */
	before = live;
	errno = 0;
	result = zed_getcwd(NULL, 0);
	check(result != NULL && result != (char *)-1, "1: getcwd(NULL, 0) is not NULL");
	check(result != NULL && strcmp(result, expected) == 0, "1: it is the cwd");
	check(live == before + 1, "1: one allocation");
	if (result != NULL) {
		check(strlen(result) + 1U <= PATH_MAX, "1: fits");
		counted_free(result);
	}
	check(live == before, "1: freed");

	/* 2. getcwd(NULL, 4096) is the same. */
	errno = 0;
	result = zed_getcwd(NULL, 4096);
	check(result != NULL && result != (char *)-1, "2: getcwd(NULL, 4096) is not NULL");
	check(result != NULL && strcmp(result, expected) == 0, "2: it is the cwd");
	if (result != NULL)
		counted_free(result);
	check(live == before, "2: freed");

	/* 3. getcwd(small, 8) with a longer path: NULL and ERANGE. */
	memset(small, 'x', sizeof(small));
	errno = 0;
	result = zed_getcwd(small, sizeof(small));
	check(result == NULL, "3: getcwd(small, 8) returns NULL");
	check(errno == ERANGE, "3: errno is ERANGE");

	/* 4. getcwd(b, 0): NULL and EINVAL. */
	errno = 0;
	result = zed_getcwd(big, 0);
	check(result == NULL, "4: getcwd(b, 0) returns NULL");
	check(errno == EINVAL, "4: errno is EINVAL");

	/* 5. getcwd(big, 4096) returns big, with the path in it. */
	memset(big, 0, sizeof(big));
	errno = 0;
	result = zed_getcwd(big, sizeof(big));
	check(result == big, "5: getcwd(big, 4096) returns big");
	check(strcmp(big, expected) == 0, "5: the path is in it");

	/* 6. getcwd(NULL, 8) with a longer path: NULL, ERANGE, nothing leaks. */
	errno = 0;
	made = zed_getcwd(NULL, sizeof(small));
	check(made == NULL, "6: getcwd(NULL, 8) returns NULL");
	check(errno == ERANGE, "6: errno is ERANGE");
	check(live == before, "6: the failed allocation is freed");

	/* 7. getcwd(NULL, n) allocates n bytes only (no trimming). */
	result = zed_getcwd(NULL, 64 + strlen(expected));
	check(result != NULL && strcmp(result, expected) == 0, "7: getcwd(NULL, n)");
	if (result != NULL)
		counted_free(result);
	check(live == before, "7: freed");

	(void)chdir("..");
	(void)rmdir(directory);
	if (failures == 0)
		(void)printf("getcwd-host-test: PASS\n");
	else
		(void)printf("getcwd-host-test: FAIL (%d)\n", failures);
	return failures == 0 ? 0 : 1;
}
