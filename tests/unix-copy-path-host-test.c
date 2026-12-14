/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for unix_copy_path() in src/kern/net/unix-socket.c (BUG-764):
 * a local address whose length ends at the end of its path, as SUN_LEN()
 * gives, is accepted; a missing, empty, foreign or over-long path is not.
 * The function is cut out of the kernel source at build time, so the test
 * runs the real code.
 *
 * awk '/^unix_copy_path\(/ { p = 1 } p { print } p && /^}/ { exit }' \
 *     src/kern/net/unix-socket.c > <out>.inc
 * cc -std=gnu99 -O1 -Wall -Wextra -Werror -I<out dir> \
 *    -fsanitize=address,undefined -fno-sanitize-recover=all \
 *    tests/unix-copy-path-host-test.c -o <out> && <out>
 *
 * The awk line starts at the function name, so the file begins with the
 * parameter list; the test supplies "static int" itself.
 */

#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>

#define UNIX_PATH_MAX	108
#define kern_memcpy	memcpy

static int
#include "unix-copy-path.inc"

static int failures;

#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			printf("FAIL line %d: %s\n", __LINE__, #cond); \
			failures++; \
		} \
	} while (0)

static void
fill(struct sockaddr_un *a, const char *path)
{
	memset(a, 'X', sizeof(*a));
	a->sun_family = AF_UNIX;
	memcpy(a->sun_path, path, strlen(path));
}

int
main(void)
{
	struct sockaddr_un a;
	char out[UNIX_PATH_MAX];
	const char *path = "/tmp/sunlen.s";
	socklen_t len;
	size_t n;

	n = strlen(path);

	/* The length SUN_LEN() gives, with no NUL inside the address. */
	memset(&a, 0, sizeof(a));
	a.sun_family = AF_UNIX;
	memcpy(a.sun_path, path, n);
	len = offsetof(struct sockaddr_un, sun_path) + n;
	memset(out, 'Z', sizeof(out));
	CHECK(unix_copy_path((struct sockaddr *)&a, len, out) == 0);
	CHECK(strcmp(out, path) == 0);

	/* The same bytes followed by garbage and no NUL in range: still n. */
	fill(&a, path);
	memset(out, 'Z', sizeof(out));
	CHECK(unix_copy_path((struct sockaddr *)&a, len, out) == 0);
	CHECK(strcmp(out, path) == 0);

	/* With the NUL counted, and with the whole structure. */
	memset(&a, 0, sizeof(a));
	a.sun_family = AF_UNIX;
	memcpy(a.sun_path, path, n);
	CHECK(unix_copy_path((struct sockaddr *)&a, len + 1, out) == 0);
	CHECK(strcmp(out, path) == 0);
	CHECK(unix_copy_path((struct sockaddr *)&a, sizeof(a), out) == 0);
	CHECK(strcmp(out, path) == 0);

	/* A path of 107 characters, with and without the NUL. */
	memset(&a, 0, sizeof(a));
	a.sun_family = AF_UNIX;
	memset(a.sun_path, 'a', UNIX_PATH_MAX - 1);
	CHECK(unix_copy_path((struct sockaddr *)&a,
	    offsetof(struct sockaddr_un, sun_path) + UNIX_PATH_MAX - 1,
	    out) == 0);
	CHECK(strlen(out) == UNIX_PATH_MAX - 1);
	CHECK(unix_copy_path((struct sockaddr *)&a, sizeof(a), out) == 0);

	/* Still refused: no path, an empty path, a path with no room. */
	CHECK(unix_copy_path((struct sockaddr *)&a,
	    offsetof(struct sockaddr_un, sun_path), out) == EINVAL);
	memset(&a, 0, sizeof(a));
	a.sun_family = AF_UNIX;
	CHECK(unix_copy_path((struct sockaddr *)&a, sizeof(a), out) == EINVAL);
	CHECK(unix_copy_path(NULL, sizeof(a), out) == EINVAL);

	/* 108 characters with no NUL cannot be kept with its NUL. */
	memset(&a, 0, sizeof(a));
	a.sun_family = AF_UNIX;
	memset(a.sun_path, 'a', UNIX_PATH_MAX);
	CHECK(unix_copy_path((struct sockaddr *)&a, sizeof(a), out) == EINVAL);

	/* A foreign family, and a length over the structure. */
	memset(&a, 0, sizeof(a));
	memcpy(a.sun_path, path, n);
	a.sun_family = AF_INET;
	CHECK(unix_copy_path((struct sockaddr *)&a, len, out) == EINVAL);
	a.sun_family = AF_UNIX;
	CHECK(unix_copy_path((struct sockaddr *)&a, sizeof(a) + 1, out) ==
	    EINVAL);

	printf("%s: %d failure(s)\n", failures == 0 ? "PASS" : "FAIL", failures);
	return failures != 0;
}
