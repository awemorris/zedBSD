/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks dp_first_path and dp_next_path (userland/desktop/drop-path): which
 * lines of a "text/uri-list" name a file, the path's decoding, the count,
 * the files read one after another and the errors.
 */

#include "userland/desktop/drop-path/drop-path.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* How many checks failed. */
static int failures;

static void check_next(void);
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

	/* The files of a list one after another. */
	check_next();

	/* The verdict. */
	if (failures != 0) {
		printf("desktop-drop-path: FAIL (%d)\n", failures);
		return 1;
	}
	printf("desktop-drop-path: PASS\n");
	return 0;
}

/* Reads lists file by file with dp_next_path. */
static void
check_next(void)
{
	static const char list[] = "# c\r\nfile:///a\r\nhttps://example.org/x\r\n\r\nfile:///tmp/b%20c\r\nfile:///%00\r\nfile://localhost/last";
	static const char long_list[] = "file:///a-name-longer-than-the-room\r\nfile:///d\r\n";
	static const char *const paths[] = { "/a", "/tmp/b c", "/last" };
	char room[64];
	char small[8];
	size_t cursor;
	size_t index;
	unsigned skipped;
	int differs;
	int error;

	/* Three files, a link and a NUL between them, no line end after the last. */
	cursor = 0U;
	skipped = 0U;
	for (index = 0U; index < 3U; index++) {
		error = dp_next_path(list, sizeof(list) - 1U, &cursor, room, sizeof(room), &skipped);
		differs = 1;
		if (error == 0)
			differs = strcmp(room, paths[index]);
		if (differs != 0) {
			printf("FAIL next %lu: error=%d path=%s\n", (unsigned long)index, error, room);
			failures++;
		}
	}

	/* The end, asked twice: the cursor stays there, and nothing more is counted. */
	error = dp_next_path(list, sizeof(list) - 1U, &cursor, room, sizeof(room), &skipped);
	if (error == ENOENT)
		error = dp_next_path(list, sizeof(list) - 1U, &cursor, room, sizeof(room), &skipped);
	if (error != ENOENT || cursor != sizeof(list) - 1U || skipped != 2U || room[0] != '\0') {
		printf("FAIL next end: error=%d cursor=%lu skipped=%u\n", error, (unsigned long)cursor, skipped);
		failures++;
	}

	/* A path too long for the room is passed over and counted. */
	cursor = 0U;
	skipped = 0U;
	error = dp_next_path(long_list, sizeof(long_list) - 1U, &cursor, small, sizeof(small), &skipped);
	differs = 1;
	if (error == 0)
		differs = strcmp(small, "/d");
	if (differs != 0 || skipped != 1U) {
		printf("FAIL next long: error=%d path=%s skipped=%u\n", error, small, skipped);
		failures++;
	}

	/* An empty list, and a missing argument. */
	cursor = 0U;
	skipped = 0U;
	error = dp_next_path("", 0U, &cursor, room, sizeof(room), &skipped);
	if (error != ENOENT || skipped != 0U) {
		printf("FAIL next empty: error=%d skipped=%u\n", error, skipped);
		failures++;
	}
	error = dp_next_path("", 0U, NULL, room, sizeof(room), &skipped);
	if (error != EINVAL) {
		printf("FAIL next no cursor: error=%d\n", error);
		failures++;
	}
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
