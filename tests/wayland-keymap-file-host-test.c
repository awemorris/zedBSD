/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the file the compositor hands its keymap in (the real
 * keymap.c): names other programs can foresee, taken before by links to a
 * file of the user's, do not lead the keymap into that file; the
 * descriptor is read only, has the whole text, and has no name left.
 *
 *   sh tests/wayland-keymap-file-host-test.sh
 */

#include "userland/desktop/wayland/keymap.h"

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* What the user's file holds, and the room for a name. */
#define TEST_KEPT		"kept"
#define TEST_PATH_ROOM		256U

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

/* Counts a check, and says which failed. */
static void
check(
	int passed,
	const char *what)
{
	/* Counted; a failure is named. */
	test_checks++;
	if (!passed) {
		test_failures++;
		printf("FAIL %s\n", what);
	}
}

/* Runs the cases; the argument is the user's file, which the test makes. */
int
main(
	int argc,
	char **argv)
{
	char names[KWL_KEYMAP_LAYOUT_COUNT][TEST_PATH_ROOM];
	char held[sizeof(TEST_KEPT) + 1U];
	struct stat status;
	uint32_t size;
	ssize_t got;
	int descriptor;
	int layout;
	int error;
	int flags;

	/* The user's file. */
	if (argc != 2)
		return 2;
	descriptor = open(argv[1], O_RDWR | O_CREAT | O_TRUNC, 0600);
	if (descriptor < 0)
		return 2;
	got = write(descriptor, TEST_KEPT, strlen(TEST_KEPT));
	if (got != (ssize_t)strlen(TEST_KEPT))
		return 2;

	/* A link to it under each name made of the process and the layout. */
	for (layout = 0; layout < (int)KWL_KEYMAP_LAYOUT_COUNT; layout++) {
		snprintf(names[layout], sizeof(names[layout]), "/tmp/keiland-keymap-%ld-%d", (long)getpid(), layout);
		error = symlink(argv[1], names[layout]);
		check(error == 0, "a link is placed");
	}

	/* Every layout's keymap is made. */
	for (layout = 0; layout < (int)KWL_KEYMAP_LAYOUT_COUNT; layout++) {
		error = kwl_keymap_set_layout(layout);
		check(error == 0, "the layout's keymap is made");
	}

	/* The links go. */
	for (layout = 0; layout < (int)KWL_KEYMAP_LAYOUT_COUNT; layout++)
		(void)unlink(names[layout]);

	/* The user's file is as it was. */
	memset(held, 0, sizeof(held));
	got = pread(descriptor, held, sizeof(held) - 1U, 0);
	check(got == (ssize_t)strlen(TEST_KEPT) && strcmp(held, TEST_KEPT) == 0, "the linked file is untouched");
	(void)close(descriptor);

	/* What a client is given. */
	size = 0U;
	descriptor = kwl_keymap_descriptor(&size);
	check(descriptor >= 0 && size > 1U, "a client is given the keymap");
	error = fstat(descriptor, &status);
	check(error == 0 && status.st_size == (off_t)size, "the file holds the whole text");
	check(status.st_nlink == 0, "the file has no name");
	check((status.st_mode & 0777) == 0600, "the file is the user's alone");
	flags = fcntl(descriptor, F_GETFL);
	check((flags & O_ACCMODE) == O_RDONLY, "the client reads only");
	(void)close(descriptor);

	/* The result. */
	printf("wayland-keymap-file: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;

	/* Succeeded. */
	return 0;
}
