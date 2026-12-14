/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for rtld_expand_search_entry() and rtld_path_join() in
 * src/rtld/string.c: how the loader turns one entry of an RPATH, RUNPATH or
 * LD_LIBRARY_PATH list into a directory ($ORIGIN, ${ORIGIN}, $LIB and
 * $PLATFORM, relative entries, the program running with privileges), and
 * how it makes a path absolute.  The loader itself runs on zedBSD system
 * calls and is tested on a target (plan/tools/rtld/rtld-origin.sh); only
 * these two pure functions can run on the host.
 *
 * Build and run:
 *   cc -std=c99 -O1 -Wall -Wextra -Werror -I. \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     tests/rtld-origin-host-test.c src/rtld/string.c \
 *     -o build/rtld-origin-host-test && \
 *     ./build/rtld-origin-host-test
 */

#include "src/rtld/rtld.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The size of a path in the loader, which is what the loader passes. */
#define PATH_SIZE 256U

static int failures;

/*
 * Expands one entry and checks the result.  A want of NULL means the entry
 * is left out (-1).  The expansion runs in a buffer whose bytes after the
 * result are poisoned, so that a write past the NUL or past the size is a
 * sanitizer error as well as a wrong answer.
 */
static void
expand(
	const char *entry,
	const char *origin,
	int secure,
	const char *want)
{
	char *out;
	int length;
	size_t origin_length;

	out = malloc(PATH_SIZE);
	if (out == NULL)
		exit(2);
	memset(out, 'Z', PATH_SIZE);
	origin_length = origin == NULL ? 0 : strlen(origin);
	length = rtld_expand_search_entry(out, PATH_SIZE, entry, strlen(entry),
					  origin, origin_length, "x86_64",
					  secure);
	if (want == NULL) {
		if (length != -1) {
			printf("FAIL: \"%s\" origin=%s secure=%d: got \"%s\", "
			       "want it left out\n",
			       entry, origin == NULL ? "NULL" : origin, secure,
			       out);
			failures++;
		} else {
			printf("ok: \"%s\" origin=%s secure=%d -> left out\n",
			       entry, origin == NULL ? "NULL" : origin, secure);
		}
		free(out);
		return;
	}
	if (length < 0 || (size_t)length != strlen(want) ||
	    strcmp(out, want) != 0) {
		printf("FAIL: \"%s\" origin=%s secure=%d: got %d \"%s\", want "
		       "\"%s\"\n",
		       entry, origin == NULL ? "NULL" : origin, secure, length,
		       length < 0 ? "" : out, want);
		failures++;
	} else {
		printf("ok: \"%s\" origin=%s secure=%d -> \"%s\"\n", entry,
		       origin == NULL ? "NULL" : origin, secure, out);
	}
	free(out);
}

/* Joins two paths and checks the result; a want of NULL is a failure to join (0). */
static void
join(
	size_t size,
	const char *directory,
	const char *path,
	const char *want)
{
	char *out;
	size_t length;

	out = malloc(size);
	if (out == NULL)
		exit(2);
	memset(out, 'Z', size);
	length = rtld_path_join(out, size, directory, path);
	if (want == NULL) {
		if (length != 0) {
			printf("FAIL: join \"%s\" + \"%s\" (size %lu): got "
			       "\"%s\", want 0\n",
			       directory, path, (unsigned long)size, out);
			failures++;
		} else {
			printf("ok: join \"%s\" + \"%s\" (size %lu) -> 0\n",
			       directory, path, (unsigned long)size);
		}
		free(out);
		return;
	}
	if (length != strlen(want) || strcmp(out, want) != 0) {
		printf("FAIL: join \"%s\" + \"%s\": got %lu \"%s\", want "
		       "\"%s\"\n",
		       directory, path, (unsigned long)length, out, want);
		failures++;
	} else {
		printf("ok: join \"%s\" + \"%s\" -> \"%s\"\n", directory, path,
		       out);
	}
	free(out);
}

int
main(void)
{
	char *big;
	char *want;
	char *joined_directory;
	char *joined_path;

	/* $ORIGIN, bare and in braces, wherever it stands. */
	expand("$ORIGIN/../lib", "/a/bin", 0, "/a/bin/../lib");
	expand("$ORIGIN", "/a/bin", 0, "/a/bin");
	expand("$ORIGIN/", "/a/bin", 0, "/a/bin/");
	expand("${ORIGIN}/x", "/a/bin", 0, "/a/bin/x");
	expand("${ORIGIN}", "/a/bin", 0, "/a/bin");
	expand("/p/$ORIGIN/q", "/a/bin", 0, "/p//a/bin/q");

	/* The origin of an object in the root directory. */
	expand("$ORIGIN/lib", "/", 0, "//lib");

	/* $LIB and $PLATFORM. */
	expand("$ORIGIN/../$LIB", "/a/bin", 0, "/a/bin/../lib");
	expand("/p/${LIB}/x", NULL, 0, "/p/lib/x");
	expand("/p/${PLATFORM}", NULL, 0, "/p/x86_64");
	expand("/p/$PLATFORM/lib", NULL, 0, "/p/x86_64/lib");

	/* A name that only begins with a token is another name. */
	expand("$ORIGINX", NULL, 0, "$ORIGINX");
	expand("$ORIGIN-x", "/a/bin", 0, "$ORIGIN-x");
	expand("$LIBX/y", NULL, 0, "$LIBX/y");
	expand("$ORIGINX", NULL, 1, NULL);

	/* An unknown name, and a dollar sign that names nothing, is kept. */
	expand("$FOO/x", NULL, 0, "$FOO/x");
	expand("/a$", NULL, 0, "/a$");
	expand("/a${", NULL, 0, "/a${");
	expand("/a${ORIGIN", "/a/bin", 0, "/a${ORIGIN");
	expand("$$", NULL, 0, "$$");

	/* No origin: the entry is left out, never kept as written. */
	expand("$ORIGIN/x", NULL, 0, NULL);
	expand("${ORIGIN}/x", NULL, 0, NULL);
	expand("/p/$ORIGIN", NULL, 1, NULL);

	/* A program running with privileges takes no $ORIGIN. */
	expand("$ORIGIN/x", "/a/bin", 1, NULL);
	expand("${ORIGIN}/x", "/a/bin", 1, NULL);
	expand("/p/$ORIGIN", "/a/bin", 1, NULL);

	/* Relative entries stay, unless the program has privileges. */
	expand("lib", NULL, 0, "lib");
	expand(".", NULL, 0, ".");
	expand("../lib", NULL, 0, "../lib");
	expand("lib", NULL, 1, NULL);
	expand(".", NULL, 1, NULL);
	expand("$LIB/x", NULL, 1, NULL);
	expand("/usr/lib", NULL, 1, "/usr/lib");
	expand("/p/${PLATFORM}", NULL, 1, "/p/x86_64");

	/* An empty entry is left out. */
	expand("", NULL, 0, NULL);
	expand("", "/a/bin", 1, NULL);

	/* An entry that grows past the size is left out. */
	big = malloc(PATH_SIZE + 64U);
	want = malloc(PATH_SIZE + 64U);
	if (big == NULL || want == NULL)
		return 2;
	memset(big, 'x', PATH_SIZE + 63U);
	big[0] = '/';
	big[PATH_SIZE + 63U] = '\0';
	expand(big, NULL, 0, NULL);

	/* The longest result is 255 characters; one more is left out. */
	memset(big, 'x', PATH_SIZE - 1U);
	big[0] = '/';
	big[PATH_SIZE - 1U] = '\0';
	expand(big, NULL, 0, big);
	big[PATH_SIZE - 2U] = '\0';
	strcat(big, "xx");
	expand(big, NULL, 0, NULL);

	/* A token whose expansion overflows is left out, and one that fits is kept. */
	memset(big, 'y', 252U);
	big[0] = '/';
	strcpy(big + 252U, "/$LIB");
	expand(big, NULL, 0, NULL);
	strcpy(big + 251U, "/$LIB");
	memcpy(want, big, 251U);
	strcpy(want + 251U, "/lib");
	expand(big, NULL, 0, want);
	strcpy(big + 250U, "/$ORIGIN");
	expand(big, "/a/bin", 0, NULL);

	/* The result of an entry is as long as the origin makes it. */
	memset(big, 'o', 200U);
	big[0] = '/';
	big[200U] = '\0';
	expand("$ORIGIN/$ORIGIN", big, 0, NULL);
	strcpy(want, big);
	strcat(want, "/z");
	expand("$ORIGIN/z", big, 0, want);
	free(big);
	free(want);

	/* Joining a directory and a path. */
	join(PATH_SIZE, "/", "x", "/x");
	join(PATH_SIZE, "/a", "b", "/a/b");
	join(PATH_SIZE, "/a/", "b", "/a/b");
	join(PATH_SIZE, "/a", "./b/c", "/a/b/c");
	join(PATH_SIZE, "/a", "././b", "/a/b");
	join(PATH_SIZE, "/a", "lib/libfoo.so", "/a/lib/libfoo.so");
	join(PATH_SIZE, "/a", "../lib/libfoo.so", "/a/../lib/libfoo.so");
	join(PATH_SIZE, "/a", ".hidden", "/a/.hidden");
	join(PATH_SIZE, "/", "./x", "/x");

	/* Nothing to join. */
	join(PATH_SIZE, "/a", "", NULL);
	join(PATH_SIZE, "/a", "./", NULL);
	join(PATH_SIZE, "", "b", NULL);

	/* The sizes: the result and its NUL must fit. */
	join(7U, "/ab", "cd", "/ab/cd");
	join(6U, "/ab", "cd", NULL);
	join(8U, "/ab", "cde", "/ab/cde");
	join(7U, "/ab", "cde", NULL);
	join(4U, "/", "abc", NULL);
	join(5U, "/", "abc", "/abc");
	join(3U, "/a", "b", NULL);
	join(1U, "/", "x", NULL);

	/* A pair that adds up to more than a path holds. */
	joined_directory = malloc(PATH_SIZE);
	joined_path = malloc(PATH_SIZE);
	if (joined_directory == NULL || joined_path == NULL)
		return 2;
	memset(joined_directory, 'd', 200U);
	joined_directory[0] = '/';
	joined_directory[200U] = '\0';
	memset(joined_path, 'p', 55U);
	joined_path[55U] = '\0';
	join(PATH_SIZE, joined_directory, joined_path, NULL);
	joined_path[54U] = '\0';
	want = malloc(PATH_SIZE);
	if (want == NULL)
		return 2;
	strcpy(want, joined_directory);
	strcat(want, "/");
	strcat(want, joined_path);
	join(PATH_SIZE, joined_directory, joined_path, want);
	free(want);
	free(joined_directory);
	free(joined_path);

	/* A missing argument joins nothing. */
	if (rtld_path_join(NULL, PATH_SIZE, "/a", "b") != 0 ||
	    rtld_path_join((char[8]){0}, 8U, NULL, "b") != 0 ||
	    rtld_path_join((char[8]){0}, 8U, "/a", NULL) != 0 ||
	    rtld_path_join((char[8]){0}, 0U, "/a", "b") != 0) {
		printf("FAIL: join with a missing argument\n");
		failures++;
	}

	/* A missing argument expands nothing. */
	if (rtld_expand_search_entry(NULL, PATH_SIZE, "x", 1U, NULL, 0U, "p", 0) != -1 ||
	    rtld_expand_search_entry((char[8]){0}, 8U, NULL, 1U, NULL, 0U, "p", 0) != -1 ||
	    rtld_expand_search_entry((char[8]){0}, 0U, "x", 1U, NULL, 0U, "p", 0) != -1) {
		printf("FAIL: expand with a missing argument\n");
		failures++;
	}

	/* $PLATFORM with no platform is left out. */
	if (rtld_expand_search_entry((char[16]){0}, 16U, "/p/$PLATFORM", 12U, NULL, 0U, NULL, 0) != -1) {
		printf("FAIL: $PLATFORM without a platform\n");
		failures++;
	}

	if (failures != 0) {
		printf("rtld-origin-host: FAIL (%d)\n", failures);
		return 1;
	}
	printf("rtld-origin-host: PASS\n");
	return 0;
}
