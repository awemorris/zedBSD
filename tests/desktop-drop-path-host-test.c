/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks dp_first_path (userland/desktop/drop-path): which lines of a
 * "text/uri-list" name a file, the path's decoding, the count and the
 * errors.
 */

#include "userland/desktop/drop-path/drop-path.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* How many checks failed. */
static int failures;

static void check(const char *what, const char *list, size_t length, size_t size, int error, const char *path, unsigned files);

/*
 * Runs the checks.
 */
int
main(void)
{
	char room[64];
	unsigned files;
	int error;

#define CHECK(what, list, size, error, path, files) check(what, list, sizeof(list) - 1U, size, error, path, files)

	/* Lists that name no file of this machine. */
	CHECK("empty", "", 64U, ENOENT, "", 0U);
	CHECK("comment", "# a comment\r\n\r\n", 64U, ENOENT, "", 0U);
	CHECK("other host", "file://other/tmp/x\r\n", 64U, ENOENT, "", 0U);
	CHECK("another scheme", "https://example.org/a\r\n", 64U, ENOENT, "", 0U);
	CHECK("no path", "file://localhost\r\n", 64U, ENOENT, "", 0U);

	/* The path: CR LF or LF, comments passed over, %XX and the host. */
	CHECK("plain", "# c\r\nfile:///tmp/a.txt\r\n", 64U, 0, "/tmp/a.txt", 1U);
	CHECK("no line end", "file:///tmp/a.txt", 64U, 0, "/tmp/a.txt", 1U);
	CHECK("space", "file:///tmp/report%201.txt\r\n", 64U, 0, "/tmp/report 1.txt", 1U);
	CHECK("japanese", "file:///tmp/%E3%81%82\n", 64U, 0, "/tmp/\xe3\x81\x82", 1U);
	CHECK("localhost", "file://localhost/tmp/x\r\n", 64U, 0, "/tmp/x", 1U);
	CHECK("not an escape", "file:///tmp/%zz\r\n", 64U, 0, "/tmp/%zz", 1U);
	CHECK("a short escape", "file:///tmp/%4\r\n", 64U, 0, "/tmp/%4", 1U);
	CHECK("after a link", "https://example.org/a\r\nfile:///tmp/b\r\n", 64U, 0, "/tmp/b", 1U);
	CHECK("three files", "file:///1\r\nfile:///2\r\n# x\r\nfile://localhost/3\r\n", 64U, 0, "/1", 3U);

	/* The errors: a NUL, and a path too long for the room. */
	CHECK("a NUL", "file:///tmp/a%00b\r\n", 64U, EINVAL, "", 1U);
	CHECK("just the room", "file:///abc\r\n", 5U, 0, "/abc", 1U);
	CHECK("one byte short", "file:///abc\r\n", 4U, ENAMETOOLONG, "", 1U);

	/* Missing arguments. */
	error = dp_first_path(NULL, 0U, room, sizeof(room), &files);
	if (error != EINVAL) {
		printf("FAIL no list: error=%d\n", error);
		failures++;
	}
	error = dp_first_path("", 0U, NULL, 0U, &files);
	if (error != EINVAL) {
		printf("FAIL no path: error=%d\n", error);
		failures++;
	}

	/* The verdict. */
	if (failures != 0) {
		printf("desktop-drop-path: FAIL (%d)\n", failures);
		return 1;
	}
	printf("desktop-drop-path: PASS\n");
	return 0;
}

/* Reads one list and compares what comes out. */
static void
check(
	const char *what,
	const char *list,
	size_t length,
	size_t size,
	int error,
	const char *path,
	unsigned files)
{
	char room[64];
	unsigned count;
	int got;
	int differs;

	/* A room filled with other bytes, so that the NUL is the module's own. */
	memset(room, 'x', sizeof(room));
	count = 99U;
	got = dp_first_path(list, length, room, size, &count);

	/* The error, the path and the count. */
	differs = 1;
	if (got == error)
		differs = strcmp(room, path);
	if (differs != 0 || count != files) {
		printf("FAIL %s: error=%d (want %d) path=%s files=%u (want %u)\n", what, got, error, got == 0 ? room : "-", count, files);
		failures++;
	}
}
