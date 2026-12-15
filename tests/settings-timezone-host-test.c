/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for Settings' time zone list (userland/desktop/settings/
 * timezone.c compiled unchanged): the zones offered, the rule of a zone's
 * name, the reading of /etc/timezone, the zone a display language suggests,
 * and the text of an offset.  The names offered are also run through the
 * test the Chromium wrapper applies to /etc/timezone, so that a name Settings
 * offers is always one that reaches Chromium.
 *
 * Build and run, from the top of the tree:
 *   sh tests/settings-timezone-host-test.sh
 *
 * The expected values are worked out by hand: the standard offsets are the
 * zones' own (Tokyo UTC+9, Kolkata UTC+5:30, New York UTC-5, Honolulu UTC-10,
 * Auckland UTC+12), and a region holds the zones the list names for it
 * (Asia 9, Europe 6, Americas 9, Oceania 3, Africa 2, UTC 1).  The last line
 * is "PASS" or "FAIL".
 */

#include "../userland/desktop/settings/timezone.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * The test's zone file, which the build names as SE_TIMEZONE_FILE: a file in
 * a directory the test owns.
 */
#ifndef TEST_DIRECTORY
#error "the build names the test's directory"
#endif

/* The number of checks that failed, and of those that ran. */
static int failures;
static int checks;

static void check(int condition, const char *what);
static void write_zone(const char *text, size_t length);
static int wrapper_takes(const char *name);
static void test_table(void);
static void test_rule(void);
static void test_read(void);
static void test_guess(void);
static void test_offset_text(void);
static void test_wrapper(void);

/* Counts one check, and reports it when it failed. */
static void
check(
	int condition,
	const char *what)
{
	/* One more check ran. */
	checks++;

	/* A failed check is printed and counted. */
	if (!condition) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

/* Puts exactly these bytes in the zone file. */
static void
write_zone(
	const char *text,
	size_t length)
{
	FILE *file;

	/* The file, made over the one before. */
	file = fopen(SE_TIMEZONE_FILE, "wb");
	if (file == NULL) {
		printf("FAIL: the test's zone file could not be made\n");
		failures++;
		return;
	}
	fwrite(text, 1, length, file);
	fclose(file);
}

/*
 * Reports whether the Chromium wrapper's check takes a name: the same
 * case patterns as www/chromium/files/chromium.sh.in, run by sh.
 */
static int
wrapper_takes(
	const char *name)
{
	char command[256];
	int status;

	/* The wrapper's patterns: empty, absolute, a byte outside the four marks, or "..", are refused. */
	(void)snprintf(command, sizeof(command),
		       "sh -c 'case \"$1\" in \"\" | /* | *[!A-Za-z0-9/_+-]* | *..*) exit 1 ;; *) exit 0 ;; esac' sh '%s'",
		       name);
	status = system(command);

	/* Succeeded: 1 when sh exited 0. */
	if (status == 0)
		return 1;
	return 0;
}

/* The list, by hand. */
static void
test_table(void)
{
	int counts[SE_TIMEZONE_REGIONS];
	int previous_region;
	int i;
	int j;
	int index;

	/* Every region's count, worked out from the list the design names. */
	memset(counts, 0, sizeof(counts));
	previous_region = 0;
	for (i = 0; i < SE_TIMEZONES; i++) {
		check(se_timezone_zones[i].region >= 0 && se_timezone_zones[i].region < SE_TIMEZONE_REGIONS, "a zone's region is a region");
		check(se_timezone_zones[i].region >= previous_region, "the zones are grouped in the regions' order");
		previous_region = se_timezone_zones[i].region;
		if (se_timezone_zones[i].region >= 0 && se_timezone_zones[i].region < SE_TIMEZONE_REGIONS)
			counts[se_timezone_zones[i].region]++;
	}
	check(counts[SE_TIMEZONE_ASIA] == 9, "Asia has 9 zones");
	check(counts[SE_TIMEZONE_EUROPE] == 6, "Europe has 6 zones");
	check(counts[SE_TIMEZONE_AMERICAS] == 9, "the Americas have 9 zones");
	check(counts[SE_TIMEZONE_OCEANIA] == 3, "Oceania has 3 zones");
	check(counts[SE_TIMEZONE_AFRICA] == 2, "Africa has 2 zones");
	check(counts[SE_TIMEZONE_UTC] == 1, "UTC has 1 zone");

	/* No region has more rows than a card shows. */
	for (i = 0; i < SE_TIMEZONE_REGIONS; i++)
		check(counts[i] <= SE_TIMEZONE_ROWS_MAX, "a region has at most 10 rows");

	/* Every name passes the rule, has a city, and is offered once. */
	for (i = 0; i < SE_TIMEZONES; i++) {
		check(se_timezone_valid(se_timezone_zones[i].name) == 1, "every name offered passes the rule");
		check(se_timezone_zones[i].city != NULL && se_timezone_zones[i].city[0] != '\0', "every zone has a city");
		check(se_timezone_zones[i].offset >= -720 && se_timezone_zones[i].offset <= 840, "an offset is between UTC-12 and UTC+14");
		check(se_timezone_zones[i].offset % 15 == 0, "an offset is a multiple of 15 minutes");
		for (j = i + 1; j < SE_TIMEZONES; j++)
			check(strcmp(se_timezone_zones[i].name, se_timezone_zones[j].name) != 0, "no name is offered twice");
	}

	/* Standard offsets worked out by hand. */
	index = se_timezone_find("Asia/Tokyo");
	check(index >= 0 && se_timezone_zones[index].offset == 540, "Tokyo is UTC+9");
	index = se_timezone_find("Asia/Kolkata");
	check(index >= 0 && se_timezone_zones[index].offset == 330, "Kolkata is UTC+5:30");
	index = se_timezone_find("America/New_York");
	check(index >= 0 && se_timezone_zones[index].offset == -300, "New York is UTC-5");
	index = se_timezone_find("Pacific/Honolulu");
	check(index >= 0 && se_timezone_zones[index].offset == -600, "Honolulu is UTC-10");
	index = se_timezone_find("Pacific/Auckland");
	check(index >= 0 && se_timezone_zones[index].offset == 720, "Auckland is UTC+12");
	index = se_timezone_find("UTC");
	check(index >= 0 && se_timezone_zones[index].offset == 0, "UTC is UTC+0");
	check(index >= 0 && se_timezone_zones[index].region == SE_TIMEZONE_UTC, "UTC is in the UTC region");
	check(se_timezone_find("Asia/Nowhere") == -1, "a name not offered is not found");
	check(se_timezone_find("") == -1, "an empty name is not found");
}

/* The rule of the name, by hand. */
static void
test_rule(void)
{
	char sixty_four[66];
	char sixty_five[67];

	/* Names the zone database uses. */
	check(se_timezone_valid("Asia/Tokyo") == 1, "Asia/Tokyo valid");
	check(se_timezone_valid("UTC") == 1, "UTC valid");
	check(se_timezone_valid("America/Argentina/Buenos_Aires") == 1, "three components valid");
	check(se_timezone_valid("Etc/GMT+9") == 1, "a plus sign valid");
	check(se_timezone_valid("Etc/GMT-14") == 1, "a minus sign valid");

	/* Names the rule refuses. */
	check(se_timezone_valid("") == 0, "empty refused");
	check(se_timezone_valid("/etc/passwd") == 0, "an absolute path refused");
	check(se_timezone_valid("-x") == 0, "a leading minus refused");
	check(se_timezone_valid("../x") == 0, "a parent step refused");
	check(se_timezone_valid("a..b") == 0, "two dots refused");
	check(se_timezone_valid("Asia//Tokyo") == 0, "an empty component refused");
	check(se_timezone_valid("Asia Tokyo") == 0, "a space refused");
	check(se_timezone_valid("Asia/Tokyo\n") == 0, "a line end refused");
	check(se_timezone_valid("Asia/T\xc3\xb6ky\xc3\xb6") == 0, "a byte above 127 refused");

	/* 64 bytes are taken and 65 are not. */
	memset(sixty_four, 'a', 64U);
	sixty_four[64] = '\0';
	check(se_timezone_valid(sixty_four) == 1, "64 bytes valid");
	memset(sixty_five, 'a', 65U);
	sixty_five[65] = '\0';
	check(se_timezone_valid(sixty_five) == 0, "65 bytes refused");
}

/* The reading of the file. */
static void
test_read(void)
{
	char name[SE_TIMEZONE_NAME_MAX + 1];
	char moved[256];
	char long_line[80];
	int got;

	/* A name and a line feed. */
	write_zone("Asia/Tokyo\n", 11U);
	got = se_timezone_read(name, sizeof(name));
	check(got == 1 && strcmp(name, "Asia/Tokyo") == 0, "a name and a line feed");

	/* A carriage return and a line feed. */
	write_zone("Asia/Tokyo\r\n", 12U);
	got = se_timezone_read(name, sizeof(name));
	check(got == 1 && strcmp(name, "Asia/Tokyo") == 0, "a carriage return and a line feed");

	/* No line end at all. */
	write_zone("Europe/Paris", 12U);
	got = se_timezone_read(name, sizeof(name));
	check(got == 1 && strcmp(name, "Europe/Paris") == 0, "no line end");

	/* Only the first line counts. */
	write_zone("UTC\nAsia/Tokyo\n", 15U);
	got = se_timezone_read(name, sizeof(name));
	check(got == 1 && strcmp(name, "UTC") == 0, "only the first line");

	/* An empty file, and an empty line. */
	write_zone("", 0U);
	got = se_timezone_read(name, sizeof(name));
	check(got == 0 && name[0] == '\0', "an empty file");
	write_zone("\n", 1U);
	got = se_timezone_read(name, sizeof(name));
	check(got == 0 && name[0] == '\0', "an empty line");

	/* Names the rule refuses are not read. */
	write_zone("../x\n", 5U);
	got = se_timezone_read(name, sizeof(name));
	check(got == 0 && name[0] == '\0', "a parent step is not read");
	write_zone("/etc/passwd\n", 12U);
	got = se_timezone_read(name, sizeof(name));
	check(got == 0 && name[0] == '\0', "an absolute path is not read");
	write_zone("Asia/Tokyo \n", 12U);
	got = se_timezone_read(name, sizeof(name));
	check(got == 0 && name[0] == '\0', "a trailing space is not read");

	/* A line of 70 bytes is longer than any name. */
	memset(long_line, 'a', 70U);
	long_line[70] = '\n';
	write_zone(long_line, 71U);
	got = se_timezone_read(name, sizeof(name));
	check(got == 0 && name[0] == '\0', "a long line is not read");

	/* A room too small for the name. */
	write_zone("Asia/Tokyo\n", 11U);
	got = se_timezone_read(name, 5U);
	check(got == 0 && name[0] == '\0', "a room too small");

	/* No file at all: the file is moved aside for the reading. */
	(void)snprintf(moved, sizeof(moved), "%s.moved", SE_TIMEZONE_FILE);
	check(rename(SE_TIMEZONE_FILE, moved) == 0, "the file is moved aside");
	got = se_timezone_read(name, sizeof(name));
	check(got == 0 && name[0] == '\0', "no file");
	check(rename(moved, SE_TIMEZONE_FILE) == 0, "the file is moved back");
}

/* The zone each display language suggests. */
static void
test_guess(void)
{
	/* ui.language's six: English, Japanese, French, Spanish, German, Chinese. */
	check(strcmp(se_timezone_guess(0), "UTC") == 0, "English suggests UTC");
	check(strcmp(se_timezone_guess(1), "Asia/Tokyo") == 0, "Japanese suggests Tokyo");
	check(strcmp(se_timezone_guess(2), "Europe/Paris") == 0, "French suggests Paris");
	check(strcmp(se_timezone_guess(3), "Europe/Madrid") == 0, "Spanish suggests Madrid");
	check(strcmp(se_timezone_guess(4), "Europe/Berlin") == 0, "German suggests Berlin");
	check(strcmp(se_timezone_guess(5), "Asia/Shanghai") == 0, "Chinese suggests Shanghai");

	/* Anything else is UTC. */
	check(strcmp(se_timezone_guess(-1), "UTC") == 0, "a negative number suggests UTC");
	check(strcmp(se_timezone_guess(6), "UTC") == 0, "an unknown number suggests UTC");

	/* Every suggestion is offered. */
	check(se_timezone_find(se_timezone_guess(1)) >= 0, "a suggestion is in the list");
	check(se_timezone_find(se_timezone_guess(5)) >= 0, "a suggestion is in the list (Chinese)");
}

/* The text of an offset. */
static void
test_offset_text(void)
{
	char text[16];
	char small[5];

	/* East, west, a half hour, none, and a half hour west. */
	se_timezone_offset_text(540, text, sizeof(text));
	check(strcmp(text, "UTC+09:00") == 0, "+540 is UTC+09:00");
	se_timezone_offset_text(-300, text, sizeof(text));
	check(strcmp(text, "UTC-05:00") == 0, "-300 is UTC-05:00");
	se_timezone_offset_text(330, text, sizeof(text));
	check(strcmp(text, "UTC+05:30") == 0, "+330 is UTC+05:30");
	se_timezone_offset_text(0, text, sizeof(text));
	check(strcmp(text, "UTC+00:00") == 0, "0 is UTC+00:00");
	se_timezone_offset_text(-570, text, sizeof(text));
	check(strcmp(text, "UTC-09:30") == 0, "-570 is UTC-09:30");
	se_timezone_offset_text(720, text, sizeof(text));
	check(strcmp(text, "UTC+12:00") == 0, "+720 is UTC+12:00");

	/* A room too small is cut and ended. */
	se_timezone_offset_text(540, small, sizeof(small));
	check(strcmp(small, "UTC+") == 0, "a small room is cut and ended");
}

/* The Chromium wrapper's test. */
static void
test_wrapper(void)
{
	int i;

	/* Every name offered reaches Chromium. */
	for (i = 0; i < SE_TIMEZONES; i++)
		check(wrapper_takes(se_timezone_zones[i].name) == 1, "the Chromium wrapper takes every name offered");

	/* The wrapper's test itself refuses what the rule refuses (the test is not vacuous). */
	check(wrapper_takes("../x") == 0, "the wrapper refuses a parent step");
	check(wrapper_takes("Asia Tokyo") == 0, "the wrapper refuses a space");
}

/* Runs every case. */
int
main(void)
{
	/* The zone file's directory, made when this is the first run. */
	(void)system("mkdir -p " TEST_DIRECTORY);

	/* Every group of checks. */
	test_table();
	test_rule();
	test_read();
	test_guess();
	test_offset_text();
	test_wrapper();

	/* The result. */
	if (failures != 0) {
		printf("settings-timezone-host-test: %d of %d checks FAILED\n", failures, checks);
		printf("FAIL\n");
		return 1;
	}

	/* Succeeded. */
	printf("settings-timezone-host-test: %d checks\n", checks);
	printf("PASS\n");
	return 0;
}
