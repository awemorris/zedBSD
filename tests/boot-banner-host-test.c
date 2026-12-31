/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the two lines the kernel says first (src/kern/boot-banner.c):
 * the release cut from a version, the whole text, and that sysinst, looking
 * in a kernel file for its identification, does not take the banner for one.
 * Built and run by tests/boot-banner-host-test.sh.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <kern/boot-banner.h>

#include "userland/base/sysinst/sysinst.h"

/* The banner of version 1.0.0-beta2, with which this test is built. */
static const char expected_banner[] =
	"\n"
	"zedBSD Release 1.0 Version Generic [Compatible / IEEE Std 1003.1-2024]\n"
	"Copyright (c) 2026-2027, Awe Morris.\n";

/* The identification a kernel file holds, which sysinst has to keep finding. */
static const char identification[] = "zedBSD 1.0.0-beta2 (0123456789 2027-01-01/clang-23.1.0)";

static int failures;

static void check(int condition, const char *name);
static void check_release(const char *version, const char *expected);
static int find_identification(const char *directory, const char *object, int with_identification, char *id, size_t size);

/*
 * Runs the checks.  argv[1] is a directory to write in and argv[2] the
 * compiled object of boot-banner.c, both from the script.
 */
int
main(
	int argc,
	char **argv)
{
	char release[8];
	char id[128];
	char line[KERN_BOOT_BANNER_LINE_MAX];
	const char *text;
	size_t length;
	int drawn;
	int error;
	int difference;

	/* The script gives both names. */
	if (argc != 3) {
		fprintf(stderr, "usage: boot-banner-host-test DIRECTORY OBJECT\n");
		return 2;
	}

	/* The release is what comes before the second point. */
	check_release("1.0.0", "1.0");
	check_release("1.0.0-beta2", "1.0");
	check_release("2.13.4", "2.13");
	check_release("3.1", "3.1");
	check_release("3", "3");

	/* A short buffer cuts the release and still ends it. */
	memset(release, 'x', sizeof(release));
	kern_boot_banner_release("12.34.5", release, 4U);
	difference = strcmp(release, "12.");
	check(difference == 0, "a short buffer");

	/* Nothing has drawn the banner before a hardware layer asks for it. */
	drawn = kern_boot_banner_drawn();
	check(!drawn, "not drawn at the start");

	/* The whole text. */
	text = kern_boot_banner();
	difference = strcmp(text, expected_banner);
	check(difference == 0, "the text");
	drawn = kern_boot_banner_drawn();
	check(!drawn, "asking for the text does not draw it");

	/* The line a login shows is the text's own, and a short buffer cuts it. */
	length = kern_boot_banner_line(line, sizeof(line));
	difference = strncmp(line, text + 1, length);
	check(difference == 0, "the line is in the text");
	check(text[1U + length] == '\n', "the line is whole");
	check(line[length] == '\0', "the line is ended");
	length = kern_boot_banner_line(line, 7U);
	difference = strcmp(line, "zedBSD");
	check(length == 6U && difference == 0, "a short buffer for the line");

	/* A hardware layer takes the same text and is remembered. */
	text = kern_boot_banner_for_hal();
	difference = strcmp(text, expected_banner);
	check(difference == 0, "the hardware layer's text");
	drawn = kern_boot_banner_drawn();
	check(drawn, "drawn after the hardware layer");

	/* sysinst finds nothing in the object and the text. */
	error = find_identification(argv[1], argv[2], 0, id, sizeof(id));
	check(error == ENOENT, "sysinst takes no banner for an identification");

	/* The same file with an identification in it gives that one. */
	error = find_identification(argv[1], argv[2], 1, id, sizeof(id));
	difference = -1;
	if (error == 0)
		difference = strcmp(id, identification);
	check(difference == 0, "sysinst finds the identification beside the banner");

	/* Says how it went. */
	if (failures != 0) {
		printf("boot-banner-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("boot-banner-host-test: PASS\n");
	return 0;
}

/* Counts and names a check that does not hold. */
static void
check(
	int condition,
	const char *name)
{
	/* A check that holds says nothing. */
	if (condition)
		return;

	/* Names the one that does not. */
	printf("boot-banner-host-test: failed: %s\n", name);
	failures++;
}

/* Checks the release of one version. */
static void
check_release(
	const char *version,
	const char *expected)
{
	char release[32];
	int difference;

	/* Cuts the release and compares it. */
	kern_boot_banner_release(version, release, sizeof(release));
	difference = strcmp(release, expected);
	check(difference == 0, version);
}

/*
 * Writes a file of the compiled object, which holds the banner's format, the
 * built banner and, when asked, an identification, and lets sysinst look for
 * one in it.
 */
static int
find_identification(
	const char *directory,
	const char *object,
	int with_identification,
	char *id,
	size_t size)
{
	static char data[65536];
	char path[1024];
	const char *banner;
	FILE *file;
	size_t length;
	int directory_fd;
	int error;

	/* The object's bytes. */
	file = fopen(object, "rb");
	if (file == NULL)
		return errno;
	length = fread(data, 1U, sizeof(data), file);
	fclose(file);

	/* The object, the banner as the console has it, and the identification. */
	snprintf(path, sizeof(path), "%s/kernel", directory);
	file = fopen(path, "wb");
	if (file == NULL)
		return errno;
	fwrite(data, 1U, length, file);
	banner = kern_boot_banner();
	fwrite(banner, 1U, strlen(banner) + 1U, file);
	if (with_identification)
		fwrite(identification, 1U, sizeof(identification), file);
	fclose(file);

	/* sysinst's own search. */
	directory_fd = open(directory, O_RDONLY | O_DIRECTORY);
	if (directory_fd < 0)
		return errno;
	error = su_kernel_build_id(directory_fd, "kernel", id, size);
	close(directory_fd);
	return error;
}
