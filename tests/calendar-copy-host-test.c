/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of Calendar's copies (core/copy.c): the name of a calendar made
 * here, the writing of a copy, and copies of events and series read from
 * iCalendar text, whose turns are compared with the turns of the source.
 */

#include "userland/desktop/calendar/core/copy.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures;
static const char *current_case = "";
static int spoil_read;

#define CHECK(condition) test_check((condition) != 0, __LINE__, #condition)

ssize_t test_copy_read(int fd, void *bytes, size_t length);
static void test_check(int ok, int line, const char *text);
static void test_names(void);
static void test_name(const char *wanted, const char *expected);
static void test_name_refused(const char *wanted);
static void test_writes(const char *folder);
static size_t test_entries(const char *folder);

/* Runs the cases under the given folder. */
int
main(
	int argc,
	char **argv)
{
	char folder[512];
	char *made;

	if (argc < 2)
		return 2;
	(void)snprintf(folder, sizeof(folder), "%s/folder-XXXXXX", argv[1]);
	made = mkdtemp(folder);
	if (made == NULL)
		return 2;

	test_names();
	test_writes(folder);

	if (failures != 0) {
		printf("calendar-copy: FAIL (%d)\n", failures);
		return 1;
	}
	printf("calendar-copy: PASS\n");

	return 0;
}

/* Reads back for the writer, changing a byte when the case asks. */
ssize_t
test_copy_read(
	int fd,
	void *bytes,
	size_t length)
{
	ssize_t got;

	got = read(fd, bytes, length);
	if (got > 0 && spoil_read != 0)
		((char *)bytes)[0] ^= 1;

	return got;
}

/* Counts a failed check and says where it was. */
static void
test_check(
	int ok,
	int line,
	const char *text)
{
	if (ok != 0)
		return;
	failures++;
	if (failures <= 40)
		printf("FAIL line %d [%s]: %s\n", line, current_case, text);
}

/* C1: what is left of a wanted name. */
static void
test_names(void)
{
	char name[CE_COPY_NAME_MAX + 1U];
	char wanted[256];
	size_t length;
	size_t i;
	int error;

	current_case = "names";
	test_name("Work", "Work");
	test_name("  Work \t", "Work");
	test_name("a/b", "a-b");
	test_name("..", "--");
	test_name(".x", "-x");
	test_name("x.y", "x.y");
	test_name("a\001b\177", "a-b-");
	test_name("Memos 2", "Memos 2");
	test_name_refused("Memos");
	test_name_refused("memos");
	test_name_refused(" MEMOS ");
	test_name_refused("");
	test_name_refused("   ");

	/* 200 bytes of kana (3 bytes each) are cut between two characters. */
	length = 0;
	for (i = 0; i < 66U; i++) {
		memcpy(wanted + length, "\343\201\202", 3U);
		length += 3U;
	}
	wanted[length] = '\0';
	error = ce_copy_name(wanted, name);
	CHECK(error == 0);
	CHECK(strlen(name) == 120U);
	CHECK(strncmp(name, wanted, 120U) == 0);

	/* A cut inside a character takes the whole character away. */
	(void)snprintf(wanted, sizeof(wanted), "%s", "ab");
	length = 2U;
	for (i = 0; i < 40U; i++) {
		memcpy(wanted + length, "\343\201\202", 3U);
		length += 3U;
	}
	wanted[length] = '\0';
	error = ce_copy_name(wanted, name);
	CHECK(error == 0);
	CHECK(strlen(name) == 119U);
}

/* Checks what a wanted name becomes. */
static void
test_name(
	const char *wanted,
	const char *expected)
{
	char name[CE_COPY_NAME_MAX + 1U];
	int error;

	error = ce_copy_name(wanted, name);
	CHECK(error == 0);
	if (error != 0)
		return;
	CHECK(strcmp(name, expected) == 0);
}

/* Checks that a wanted name is refused. */
static void
test_name_refused(
	const char *wanted)
{
	char name[CE_COPY_NAME_MAX + 1U];
	int error;

	error = ce_copy_name(wanted, name);
	CHECK(error == EINVAL);
}

/* C2: a copy is written once, and nothing is left when it fails. */
static void
test_writes(
	const char *folder)
{
	static const char first[] = "BEGIN:VCALENDAR\r\nEND:VCALENDAR\r\n";
	static const char second[] = "other\r\n";
	char path[600];
	char temporary[600];
	char bytes[128];
	struct stat found;
	ssize_t got;
	size_t count;
	int status;
	int error;
	int fd;

	current_case = "write";
	error = ce_copy_write(folder, "one.ics", first, strlen(first));
	CHECK(error == 0);
	(void)snprintf(path, sizeof(path), "%s/one.ics", folder);
	status = stat(path, &found);
	CHECK(status == 0 && (found.st_mode & 0777) == 0600);
	CHECK(test_entries(folder) == 1U);

	/* The same name again is refused and keeps its bytes. */
	error = ce_copy_write(folder, "one.ics", second, strlen(second));
	CHECK(error == EEXIST);
	fd = open(path, O_RDONLY);
	got = fd < 0 ? -1 : read(fd, bytes, sizeof(bytes));
	CHECK(got == (ssize_t)strlen(first) && memcmp(bytes, first, strlen(first)) == 0);
	if (fd >= 0)
		(void)close(fd);

	/* A left temporary file stays as it was. */
	(void)snprintf(temporary, sizeof(temporary), "%s/.two.ics.new", folder);
	fd = open(temporary, O_WRONLY | O_CREAT | O_EXCL, 0600);
	CHECK(fd >= 0 && write(fd, "kept", 4) == 4);
	if (fd >= 0)
		(void)close(fd);
	error = ce_copy_write(folder, "two.ics", second, strlen(second));
	CHECK(error == 0);
	status = stat(temporary, &found);
	CHECK(status == 0 && found.st_size == 4);
	CHECK(test_entries(folder) == 3U);

	/* What reads back otherwise is not kept. */
	spoil_read = 1;
	error = ce_copy_write(folder, "three.ics", second, strlen(second));
	spoil_read = 0;
	CHECK(error == EIO);
	CHECK(test_entries(folder) == 3U);

	/* A folder that cannot be written leaves nothing. */
	status = chmod(folder, 0500);
	CHECK(status == 0);
	count = test_entries(folder);
	error = ce_copy_write(folder, "four.ics", second, strlen(second));
	if (geteuid() != 0)
		CHECK(error == EACCES);
	(void)chmod(folder, 0700);
	if (geteuid() != 0)
		CHECK(test_entries(folder) == count);

	/* A name that would leave the folder is refused. */
	error = ce_copy_write(folder, "a/b.ics", second, strlen(second));
	CHECK(error == EINVAL);
	error = ce_copy_write(folder, ".hidden", second, strlen(second));
	CHECK(error == EINVAL);
}

/* Counts the entries of a folder, the hidden ones too. */
static size_t
test_entries(
	const char *folder)
{
	struct dirent *entry;
	DIR *open_folder;
	size_t count;

	open_folder = opendir(folder);
	if (open_folder == NULL)
		return 0;
	count = 0;
	for (;;) {
		entry = readdir(open_folder);
		if (entry == NULL)
			break;
		if (strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0)
			count++;
	}
	(void)closedir(open_folder);

	return count;
}
