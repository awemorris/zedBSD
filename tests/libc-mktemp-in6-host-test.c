/* Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib */
/*
 * Host test of mktemp (src/libc/tempnam.c) and IN6_ARE_ADDR_EQUAL
 * (include/libc/netinet/in.h).  tests/libc-mktemp-in6-host-test.sh builds it
 * with lstat and arc4random replaced by the stubs below and the names the
 * source defines renamed.
 */

#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int failures;
static int errno_value;

#define CHECK(cond)							\
	do {								\
		if (!(cond)) {						\
			printf("FAIL line %d: %s\n", __LINE__, #cond);	\
			failures++;					\
		}							\
	} while (0)

int *
__libc_errno_location(void)
{
	return &errno_value;
}

static uint32_t random_state = 12345U;

uint32_t
zed_arc4random(void)
{
	random_state = random_state * 1664525U + 1013904223U;
	return random_state >> 3;
}

/* How many lstat calls report an existing file before one reports ENOENT. */
static int exist_count;
static int lstat_calls;
static int lstat_error;	/* when non-zero, the errno every call fails with */
static char last_lstat_path[256];

int
zed_lstat(const char *path, struct stat *status)
{
	(void)status;
	lstat_calls++;
	strncpy(last_lstat_path, path, sizeof(last_lstat_path) - 1U);
	if (lstat_error != 0) {
		errno = lstat_error;
		return -1;
	}
	if (exist_count > 0) {
		exist_count--;
		return 0;
	}
	errno = ENOENT;
	return -1;
}

static void
reset(void)
{
	exist_count = 0;
	lstat_calls = 0;
	lstat_error = 0;
	errno_value = 0;
	last_lstat_path[0] = '\0';
}

static int
all_alnum(const char *s, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++) {
		char c = s[i];

		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
		      (c >= '0' && c <= '9')))
			return 0;
	}
	return 1;
}

static void
test_mktemp(void)
{
	char path[64];
	char first[64];
	char *result;

	/* A free name replaces the six characters and keeps the rest. */
	reset();
	strcpy(path, "/x/fooXXXXXX");
	result = zed_mktemp(path);
	CHECK(result == path);
	CHECK(strncmp(path, "/x/foo", 6) == 0);
	CHECK(strlen(path) == 12U);
	CHECK(all_alnum(path + 6, 6));
	CHECK(strcmp(path + 6, "XXXXXX") != 0);
	CHECK(lstat_calls == 1);
	CHECK(strcmp(last_lstat_path, path) == 0);

	/* A taken name is tried again with another. */
	reset();
	strcpy(path, "tmpXXXXXX");
	zed_mktemp(path);
	strcpy(first, path);
	reset();
	exist_count = 3;
	strcpy(path, "tmpXXXXXX");
	result = zed_mktemp(path);
	CHECK(result == path);
	CHECK(lstat_calls == 4);
	CHECK(path[0] == 't' && all_alnum(path + 3, 6));

	/* Too short, no X, or the X not last: EINVAL and an empty string. */
	reset();
	strcpy(path, "abc");
	result = zed_mktemp(path);
	CHECK(result == path);
	CHECK(path[0] == '\0');
	CHECK(errno_value == EINVAL);
	CHECK(lstat_calls == 0);
	reset();
	strcpy(path, "fooXXXXX");
	zed_mktemp(path);
	CHECK(path[0] == '\0' && errno_value == EINVAL);
	reset();
	strcpy(path, "fooXXXXXXa");
	zed_mktemp(path);
	CHECK(path[0] == '\0' && errno_value == EINVAL);
	reset();
	result = zed_mktemp(NULL);
	CHECK(result == NULL && errno_value == EINVAL);

	/* Any lstat failure other than ENOENT empties the template. */
	reset();
	lstat_error = EACCES;
	strcpy(path, "fooXXXXXX");
	result = zed_mktemp(path);
	CHECK(result == path);
	CHECK(path[0] == '\0');
	CHECK(errno_value == EACCES);

	/* Every name taken: EEXIST after TMP_MAX tries. */
	reset();
	exist_count = 1 << 30;
	strcpy(path, "fooXXXXXX");
	result = zed_mktemp(path);
	CHECK(result == path);
	CHECK(path[0] == '\0');
	CHECK(errno_value == EEXIST);
	CHECK(lstat_calls == TMP_MAX);
}

static void
test_in6(void)
{
	struct in6_addr a;
	struct in6_addr b;
	int i;

	memset(&a, 0, sizeof(a));
	memset(&b, 0, sizeof(b));
	CHECK(IN6_ARE_ADDR_EQUAL(&a, &b));
	for (i = 0; i < 16; i++)
		a.s6_addr[i] = (uint8_t)(i * 17 + 1);
	b = a;
	CHECK(IN6_ARE_ADDR_EQUAL(&a, &b));
	for (i = 0; i < 16; i++) {
		b = a;
		b.s6_addr[i] ^= 0x01;
		CHECK(!IN6_ARE_ADDR_EQUAL(&a, &b));
		CHECK(!IN6_ARE_ADDR_EQUAL(&b, &a));
	}
}

int
main(void)
{
	test_mktemp();
	test_in6();
	if (failures == 0) {
		printf("libc-mktemp-in6-host-test: PASS\n");
		return 0;
	}
	printf("libc-mktemp-in6-host-test: FAIL (%d)\n", failures);
	return 1;
}
