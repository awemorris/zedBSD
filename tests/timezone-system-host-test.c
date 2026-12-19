/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the system time zone of libc (the part of src/libc/posix.c
 * that decides the zone, and the table of src/libc/timezone-table.c).
 *
 * The time zone functions of posix.c are cut out of that file and compiled
 * here, with their names changed so that they do not meet those of the host,
 * and with LIBC_TIMEZONE_FILE pointing at a file of the test.  The host's
 * stat, open, read, getenv and clock_gettime stand in for the system's.
 *
 * The test checks: with TZ not set the zone is the one the file names, and
 * UTC when there is no file or it holds nothing valid; TZ="" is UTC;
 * TZ=Asia/Tokyo, TZ=:Asia/Tokyo and TZ=JST-9 are the same zone; an unknown
 * name is UTC; a file replaced by a rename is seen after a second, or at
 * once by tzset; the file is looked at no more than once a second, and a
 * file whose identity did not change is not read again; errno is left
 * alone; and each of the 31 zones of the table equals the host's own
 * zone of that name, in offset, abbreviation and daylight flag, at many
 * times (December and June of two years, and every hour of 2026).
 *
 * Build and run with tests/timezone-system-host-test.sh.
 */

#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "timezone-internal.h"

/* The host's own conversion, in timezone-system-host-ref.c. */
int ref_zone(const char *name, time_t when, long *offset, char *abbr, int *isdst);

/* The stand-in of the system call the cut-out reader makes: read(2) of the host. */
#define KERN_SYS_read 1
static intptr_t
call(
	uint32_t number,
	uintptr_t a0,
	uintptr_t a1,
	uintptr_t a2,
	uintptr_t a3,
	uintptr_t a4,
	uintptr_t a5)
{
	(void)number;
	(void)a3;
	(void)a4;
	(void)a5;
	return (intptr_t)read((int)a0, (void *)a1, (size_t)a2);
}

/* The cut-out functions and the file they read. */
#include TIMEZONE_CUT_INC

/* How many checks failed. */
static int failures;

/* Records one check. */
static void
check(
	int ok,
	const char *what)
{
	/* Handles a check that failed. */
	if (!ok) {
		failures++;

		/* The first few are named; the rest are only counted. */
		if (failures <= 20)
			printf("FAIL: %s\n", what);
	}
}

/* Writes the file of the test with the given content, in place. */
static void
file_write(
	const char *content)
{
	FILE *file;

	file = fopen(LIBC_TIMEZONE_FILE, "w");
	if (file == NULL) {
		printf("cannot write %s\n", LIBC_TIMEZONE_FILE);
		exit(2);
	}
	fputs(content, file);
	fclose(file);
}

/* Replaces the file of the test with a new file that has the content, by rename. */
static void
file_replace(
	const char *content)
{
	char path[512];
	FILE *file;

	snprintf(path, sizeof(path), "%s.new", LIBC_TIMEZONE_FILE);
	file = fopen(path, "w");
	if (file == NULL) {
		printf("cannot write %s\n", path);
		exit(2);
	}
	fputs(content, file);
	fclose(file);
	if (rename(path, LIBC_TIMEZONE_FILE) != 0) {
		printf("cannot rename %s\n", path);
		exit(2);
	}
}

/* Takes the file away. */
static void
file_remove(
	void)
{
	unlink(LIBC_TIMEZONE_FILE);
}

/* Tells the offset east of UTC and the abbreviation the library gives for a time. */
static long
zone_at(
	time_t when,
	char *abbr)
{
	struct tm result;

	memset(&result, 0, sizeof(result));
	zed_localtime_r(&when, &result);
	strcpy(abbr, result.tm_zone);
	return result.tm_gmtoff;
}

/* Sleeps a little over a second so that the file is looked at again. */
static void
wait_a_second(void)
{
	struct timespec pause;

	pause.tv_sec = 1;
	pause.tv_nsec = 150000000L;
	nanosleep(&pause, NULL);
}

/*
 * The times a zone is compared at, as UTC seconds: the first four are a
 * northern winter and a summer of two years, and then every hour of 2026
 * (so that each change between standard and daylight time falls between two
 * samples, and the hours around it are met).
 */
#define SAMPLE_FIXED 4
#define SAMPLE_STEPS 8760
#define SAMPLE_COUNT (SAMPLE_FIXED + SAMPLE_STEPS)
static time_t sample_times[SAMPLE_COUNT] = {
	1766145600, 1781870400, 1798804800, 1790769600
};

/* The names of the table: the 30 zones Settings offers and Etc/UTC. */
static const char *const zone_names[] = {
	"Asia/Tokyo", "Asia/Seoul", "Asia/Shanghai", "Asia/Taipei",
	"Asia/Hong_Kong", "Asia/Singapore", "Asia/Bangkok", "Asia/Kolkata",
	"Asia/Dubai", "Europe/London", "Europe/Paris", "Europe/Berlin",
	"Europe/Madrid", "Europe/Rome", "Europe/Moscow", "America/New_York",
	"America/Chicago", "America/Denver", "America/Los_Angeles",
	"America/Anchorage", "Pacific/Honolulu", "America/Toronto",
	"America/Mexico_City", "America/Sao_Paulo", "Australia/Sydney",
	"Australia/Perth", "Pacific/Auckland", "Africa/Cairo",
	"Africa/Johannesburg", "UTC", "Etc/UTC"
};

/* Compares the zone the library gives for a name with the host's, at each sample time. */
static void
compare_with_host(
	const char *name,
	int through_file)
{
	char label[320];
	char abbr[32];
	static char ref_abbr[SAMPLE_COUNT][32];
	static long ref_offset[SAMPLE_COUNT];
	static int ref_isdst[SAMPLE_COUNT];
	char first_label[200];
	struct tm result;
	size_t i;
	int different;

	/* The host's zone at each time, taken first because the host reads TZ. */
	for (i = 0; i < SAMPLE_COUNT; i++)
		ref_zone(name, sample_times[i], &ref_offset[i], ref_abbr[i], &ref_isdst[i]);

	/* Selects the zone the way the case asks: by TZ, or by the file. */
	if (through_file) {
		unsetenv("TZ");
		file_replace(name);
		zed_tzset();
	} else {
		setenv("TZ", name, 1);
		zed_tzset();
	}

	/* Compares at each time, and keeps the first difference to name. */
	different = 0;
	first_label[0] = '\0';
	for (i = 0; i < SAMPLE_COUNT; i++) {
		memset(&result, 0, sizeof(result));
		zed_localtime_r(&sample_times[i], &result);
		strcpy(abbr, result.tm_zone);

		/* Handles a time at which the library and the host agree. */
		if (result.tm_gmtoff == ref_offset[i] &&
		    strcmp(abbr, ref_abbr[i]) == 0 &&
		    result.tm_isdst == ref_isdst[i])
			continue;

		/* Counts the difference and describes the first. */
		if (different == 0)
			snprintf(first_label, sizeof(first_label), "first at %ld: offset %ld/%ld abbr %.8s/%.8s dst %d/%d",
			    (long)sample_times[i], result.tm_gmtoff, ref_offset[i],
			    abbr, ref_abbr[i], result.tm_isdst, ref_isdst[i]);
		different++;
	}
	snprintf(label, sizeof(label), "%.40s (%s) equals the host at all %d times, but %d differ (%s)",
	    name, through_file ? "file" : "TZ", SAMPLE_COUNT, different, first_label);
	check(different == 0, label);
}

int
main(void)
{
	char abbr[32];
	struct stat before;
	struct timespec stamps[2];
	size_t i;
	long offset;
	int saved;

	/* The samples after the fixed ones: every hour from 2026-01-01. */
	for (i = 0; i < SAMPLE_STEPS; i++)
		sample_times[SAMPLE_FIXED + i] = 1767225600 + (time_t)i * 3600;

	/* Nothing set and no file: UTC. */
	unsetenv("TZ");
	file_remove();
	zed_tzset();
	offset = zone_at(sample_times[0], abbr);
	check(offset == 0 && strcmp(abbr, "UTC") == 0, "no TZ and no file is UTC");

	/* errno is left as it was by a look at a file that is not there. */
	wait_a_second();
	errno = 1234;
	zone_at(sample_times[0], abbr);
	saved = errno;
	check(saved == 1234, "errno is left alone");

	/* errno is left as it was also when the file is read, and by tzset. */
	file_replace("Asia/Tokyo\n");
	errno = 1234;
	zed_tzset();
	saved = errno;
	check(saved == 1234, "errno is left alone by tzset reading the file");
	file_replace("Asia/Seoul\n");
	wait_a_second();
	errno = 1234;
	zone_at(sample_times[0], abbr);
	saved = errno;
	check(saved == 1234, "errno is left alone by a look that reads the file");

	/* The file names the zone. */
	file_replace("Asia/Tokyo\n");
	zed_tzset();
	offset = zone_at(sample_times[1], abbr);
	check(offset == 32400 && strcmp(abbr, "JST") == 0, "file Asia/Tokyo is JST +0900");

	/* A carriage return and a second line do not matter. */
	file_replace("Asia/Seoul\r\nAsia/Tokyo\n");
	zed_tzset();
	offset = zone_at(sample_times[1], abbr);
	check(offset == 32400 && strcmp(abbr, "KST") == 0, "first line only, CR dropped");

	/* TZ in three forms is the same zone, and wins over the file. */
	file_replace("Europe/Paris\n");
	setenv("TZ", "Asia/Tokyo", 1);
	zed_tzset();
	offset = zone_at(sample_times[0], abbr);
	check(offset == 32400 && strcmp(abbr, "JST") == 0, "TZ=Asia/Tokyo");
	setenv("TZ", ":Asia/Tokyo", 1);
	zed_tzset();
	offset = zone_at(sample_times[0], abbr);
	check(offset == 32400 && strcmp(abbr, "JST") == 0, "TZ=:Asia/Tokyo");
	setenv("TZ", "JST-9", 1);
	zed_tzset();
	offset = zone_at(sample_times[0], abbr);
	check(offset == 32400 && strcmp(abbr, "JST") == 0, "TZ=JST-9");

	/* A change of TZ is seen without tzset, as before. */
	setenv("TZ", "EST5EDT,M3.2.0,M11.1.0", 1);
	offset = zone_at(sample_times[0], abbr);
	check(offset == -18000 && strcmp(abbr, "EST") == 0, "TZ changed without tzset");

	/* An empty TZ is UTC, though the file names a zone. */
	setenv("TZ", "", 1);
	zed_tzset();
	offset = zone_at(sample_times[0], abbr);
	check(offset == 0 && strcmp(abbr, "UTC") == 0, "TZ empty is UTC");

	/* A name nobody knows is UTC, in TZ and in the file. */
	setenv("TZ", "Foo/Bar", 1);
	zed_tzset();
	offset = zone_at(sample_times[0], abbr);
	check(offset == 0 && strcmp(abbr, "UTC") == 0, "TZ=Foo/Bar is UTC");
	setenv("TZ", ":Foo/Bar", 1);
	zed_tzset();
	offset = zone_at(sample_times[0], abbr);
	check(offset == 0, "TZ=:Foo/Bar is UTC");
	unsetenv("TZ");
	file_replace("Foo/Bar\n");
	zed_tzset();
	offset = zone_at(sample_times[0], abbr);
	check(offset == 0 && strcmp(abbr, "UTC") == 0, "file Foo/Bar is UTC");

	/* Contents the rule refuses are UTC, though a zone follows. */
	{
		static const char *const bad[] = {
			"/usr/share/zoneinfo/Asia/Tokyo\n", "../Asia/Tokyo\n",
			"Asia//Tokyo\n", "-Asia/Tokyo\n", "Asia/Tok yo\n",
			"\n", "", "Asia/Tokyo/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\n"
		};

		for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
			file_replace(bad[i]);
			zed_tzset();
			offset = zone_at(sample_times[0], abbr);
			check(offset == 0, bad[i][0] == '\0' ? "empty file is UTC" : "invalid file content is UTC");
		}
	}

	/* A file replaced by a rename is seen by tzset at once. */
	file_replace("Asia/Tokyo\n");
	zed_tzset();
	file_replace("America/New_York\n");
	zed_tzset();
	offset = zone_at(sample_times[0], abbr);
	check(offset == -18000 && strcmp(abbr, "EST") == 0, "rename seen by tzset at once");

	/* Within a second the file is not looked at again; after it, it is. */
	file_replace("Asia/Tokyo\n");
	zed_tzset();
	file_replace("Europe/Paris\n");
	offset = zone_at(sample_times[0], abbr);
	check(offset == 32400, "file looked at no more than once a second");
	wait_a_second();
	offset = zone_at(sample_times[0], abbr);
	check(offset == 3600 && strcmp(abbr, "CET") == 0, "rename seen after a second");

	/* The file taken away is UTC after a second, and errno is still as it was. */
	file_remove();
	wait_a_second();
	errno = 1234;
	offset = zone_at(sample_times[0], abbr);
	saved = errno;
	check(saved == 1234, "errno is left alone when the file has gone");
	check(offset == 0, "file removed is UTC after a second");

	/* The file put back is seen. */
	file_replace("Asia/Tokyo\n");
	wait_a_second();
	offset = zone_at(sample_times[0], abbr);
	check(offset == 32400, "file put back is seen after a second");

	/* A file whose device, inode, size and time are as they were is not read again. */
	file_replace("Asia/Tokyo\n");
	zed_tzset();
	stat(LIBC_TIMEZONE_FILE, &before);
	file_write("Asia/Seoul\n");
	stamps[0] = before.st_atim;
	stamps[1] = before.st_mtim;
	utimensat(AT_FDCWD, LIBC_TIMEZONE_FILE, stamps, 0);
	wait_a_second();
	offset = zone_at(sample_times[0], abbr);
	check(strcmp(abbr, "JST") == 0, "same identity is not read again");

	/* A file written in place with another size is read again. */
	file_write("Asia/Hong_Kong\n");
	wait_a_second();
	offset = zone_at(sample_times[0], abbr);
	check(offset == 28800 && strcmp(abbr, "HKT") == 0, "size change is read again");

	/* Each zone of the table equals the host's, by TZ and by the file. */
	for (i = 0; i < sizeof(zone_names) / sizeof(zone_names[0]); i++) {
		compare_with_host(zone_names[i], 0);
		compare_with_host(zone_names[i], 1);
	}

	file_remove();

	/* The result. */
	if (failures != 0) {
		printf("timezone-system-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("timezone-system-host-test: PASS\n");
	return 0;
}
