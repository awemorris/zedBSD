/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the search of src/libc/locale-db.c for the file of a locale
 * by name: each directory of LOCPATH is tried as DIR/NAME/locale.zloc and then
 * as the file DIR/NAME, and a directory is never taken for the file.
 *
 * The program is built by tests/locale-path-host-test.sh with the host's
 * headers; it takes a directory it may fill as its one argument.  The
 * expected answers below come from the rules above, not from the library's
 * output.
 */

#include <errno.h>
#include <locale.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "src/libc/locale-db.h"

int issetugid(void);

static int checks;
static int failures;

/* Counts one check and reports it when it fails. */
static void
check(int condition, const char *what)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL: %s\n", what);
	}
}

/* Writes a big-endian 32-bit number. */
static void
put32(unsigned char *bytes, uint32_t value)
{
	bytes[0] = (unsigned char)(value >> 24);
	bytes[1] = (unsigned char)(value >> 16);
	bytes[2] = (unsigned char)(value >> 8);
	bytes[3] = (unsigned char)value;
}

/*
 * Writes a record of version 1 with the one key CODESET set to codeset
 * ("UTF-8" or "US-ASCII").  The layout is the one locale-format.h
 * describes: a 28 byte header, one 16 byte entry, then the string.
 */
static void
write_record(const char *path, const char *codeset)
{
	unsigned char data[128];
	size_t length;
	FILE *stream;

	length = strlen(codeset);
	memset(data, 0, sizeof(data));
	memcpy(data, "ZLOCALE1", 8);
	put32(data + 8, 1);
	put32(data + 12, 28);
	put32(data + 16, 1);
	put32(data + 20, 28);
	put32(data + 24, 44);
	put32(data + 28, KERN_LOCALE_KEY_CODESET);
	put32(data + 32, (uint32_t)LC_CTYPE);
	put32(data + 36, 44);
	put32(data + 40, (uint32_t)length);
	memcpy(data + 44, codeset, length + 1U);
	stream = fopen(path, "wb");
	if (stream == NULL) {
		perror(path);
		exit(2);
	}
	fwrite(data, 1, 44U + length + 1U, stream);
	fclose(stream);
}

/* Makes a directory. */
static void
make_directory(const char *path)
{
	if (mkdir(path, 0755) != 0) {
		perror(path);
		exit(2);
	}
}

/* Builds a path from a directory and a tail. */
static void
join(char *result, size_t size, const char *directory, const char *tail)
{
	snprintf(result, size, "%s/%s", directory, tail);
}

/* Loads a locale by name under a LOCPATH and reports its utf8 flag, or -1 when it failed. */
static int
load_utf8(const char *locpath, const char *name, int *error)
{
	struct zed_locale_record *record;

	setenv("LOCPATH", locpath, 1);
	errno = 0;
	record = zed_locale_record_load(name);
	*error = errno;
	if (record == NULL)
		return -1;
	return (int)zed_locale_record_utf8(record);
}

int
main(int argc, char **argv)
{
	char area[512];
	char other[512];
	char path[1024];
	char both[1100];
	int error;
	int utf8;

	if (argc != 2) {
		fprintf(stderr, "usage: locale-path-host-test directory\n");
		return 2;
	}

	/* Two LOCPATH directories, area and other. */
	join(area, sizeof(area), argv[1], "area");
	join(other, sizeof(other), argv[1], "other");
	make_directory(area);
	make_directory(other);

	/* area/xx/locale.zloc, in UTF-8: the shape of the standard place. */
	join(path, sizeof(path), area, "xx");
	make_directory(path);
	join(path, sizeof(path), area, "xx/locale.zloc");
	write_record(path, "UTF-8");

	/* other/yy, a file in US-ASCII: the older shape. */
	join(path, sizeof(path), other, "yy");
	write_record(path, "US-ASCII");

	/* area/pp/locale.zloc (US-ASCII) and other/pp (UTF-8). */
	join(path, sizeof(path), area, "pp");
	make_directory(path);
	join(path, sizeof(path), area, "pp/locale.zloc");
	write_record(path, "US-ASCII");
	join(path, sizeof(path), other, "pp");
	write_record(path, "UTF-8");

	/* area/rr/locale.zloc (UTF-8) and other/rr (US-ASCII). */
	join(path, sizeof(path), area, "rr");
	make_directory(path);
	join(path, sizeof(path), area, "rr/locale.zloc");
	write_record(path, "UTF-8");
	join(path, sizeof(path), other, "rr");
	write_record(path, "US-ASCII");

	/*
	 * area/no-data is a directory with no locale.zloc in it.  The name has
	 * a hyphen, so it is not one taken as a UTF-8 locale without a record.
	 */
	join(path, sizeof(path), area, "no-data");
	make_directory(path);

	/* LOCPATH naming the directory of a locale in the standard shape finds it. */
	utf8 = load_utf8(area, "xx", &error);
	check(utf8 == 1, "LOCPATH=area finds area/xx/locale.zloc (UTF-8)");

	/* LOCPATH naming a directory of files finds the older shape. */
	utf8 = load_utf8(other, "yy", &error);
	check(utf8 == 0, "LOCPATH=other finds the file other/yy (US-ASCII)");

	/* A name missing from the first directory is looked for in the next. */
	snprintf(both, sizeof(both), "%s:%s", area, other);
	utf8 = load_utf8(both, "yy", &error);
	check(utf8 == 0, "area:other finds the file other/yy (US-ASCII) in its second directory");

	/* The first directory that has the locale wins, whatever its shape. */
	snprintf(both, sizeof(both), "%s:%s", other, area);
	utf8 = load_utf8(both, "pp", &error);
	check(utf8 == 1, "other:area takes the file other/pp (UTF-8) before area/pp/locale.zloc");
	snprintf(both, sizeof(both), "%s:%s", area, other);
	utf8 = load_utf8(both, "rr", &error);
	check(utf8 == 1, "area:other takes area/rr/locale.zloc (UTF-8) before the file other/rr");

	/* A directory is not taken for the file: the search goes on to the standard place, where the locale is not. */
	utf8 = load_utf8(area, "no-data", &error);
	check(utf8 == -1, "a directory without locale.zloc is not a locale");
	check(error == ENOENT, "the failure comes from the standard place (ENOENT), not from a directory taken for a file (EINVAL)");

	printf("locale-path-host-test: %d checks, %d failed\n", checks, failures);
	return failures == 0 ? 0 : 1;
}

/* A program run with another user's privilege is not simulated here. */
int
issetugid(void)
{
	return 0;
}
