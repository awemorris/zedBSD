/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The record Image Viewer leaves in the trash names the whole path of the
 * image, however the image was named when it was opened: Files puts it
 * back where the record says.
 *
 *   test FOLDER	an empty folder of the test's own
 */

#include "userland/desktop/imageview/imageview.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures;

static void check_record(const char *given, const char *expected);
static void make_file(const char *path);

/* Runs the checks. */
int
main(
	int argc,
	char **argv)
{
	char root[1024];
	char expected[2048];

	/* The folder is the home, and holds the trash. */
	if (argc < 2 || chdir(argv[1]) != 0 || getcwd(root, sizeof(root)) == NULL)
		return 2;
	setenv("HOME", root, 1);
	unsetenv("XDG_DATA_HOME");
	(void)mkdir("Pictures", 0755);

	/* A path from the working folder. */
	snprintf(expected, sizeof(expected), "Path=%s/Pictures/a.png\n", root);
	check_record("Pictures/a.png", expected);

	/* A bare name. */
	snprintf(expected, sizeof(expected), "Path=%s/b.png\n", root);
	check_record("b.png", expected);

	/* A path through the parent. */
	snprintf(expected, sizeof(expected), "Path=%s/c.png\n", root);
	check_record("Pictures/../c.png", expected);

	/* The outcome. */
	if (failures != 0) {
		printf("FAIL (%d)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}

/* Moves a new file to the trash, and compares the path its record names. */
static void
check_record(
	const char *given,
	const char *expected)
{
	char trashed[4096];
	char record[8192];
	char text[4096];
	const char *base;
	char *files;
	FILE *file;
	size_t length;
	int error;

	/* The file, into the trash. */
	make_file(given);
	error = iv_share_trash(given, trashed, sizeof(trashed));
	files = error == 0 ? strstr(trashed, "/files/") : NULL;
	if (files == NULL || access(trashed, F_OK) != 0 || access(given, F_OK) == 0) {
		printf("FAIL %s: not in the trash (error %d)\n", given, error);
		failures++;
		return;
	}

	/* Its record, read whole. */
	base = files + strlen("/files/");
	snprintf(record, sizeof(record), "%.*s/info/%s.trashinfo", (int)(files - trashed), trashed, base);
	file = fopen(record, "r");
	length = 0;
	if (file != NULL) {
		length = fread(text, 1, sizeof(text) - 1, file);
		fclose(file);
	}
	text[length] = '\0';

	/* The path it names. */
	if (strstr(text, expected) == NULL) {
		printf("FAIL %s: want %s got %s\n", given, expected, text);
		failures++;
	}
}

/* Makes a small file. */
static void
make_file(
	const char *path)
{
	FILE *file;

	/* A few bytes are enough: nothing decodes it. */
	file = fopen(path, "w");
	if (file == NULL)
		exit(2);
	fputs("image", file);
	fclose(file);
}
