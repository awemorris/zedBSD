/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * getdate: reads a date and time from text by the templates of the file
 * that the DATEMSK environment variable names.
 *
 * Each line of that file is a strptime format.  The first line that matches
 * the whole input decides, and the members the input left out are filled in
 * from the current local time as the specification describes.
 *
 * Choices of this implementation where the specification is silent:
 * - A year with no month or day is January 1 of that year.
 * - A day of the month with no month and no year is that day of the current
 *   month and year.
 * - A blank line of the template file is not a template.
 * - %Z accepts the two names of the local zone only; any other name is an
 *   invalid input specification (error 8).
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "strptime-internal.h"

/* How many months a year has. */
#define MONTHS_IN_YEAR 12

/*
 * The error getdate reports, as the specification numbers them.
 *
 * It is a process-wide variable because that is the interface; getdate is
 * not thread-safe.
 */
int getdate_err;

/*
 * The broken-down time that getdate returns.
 *
 * It is overwritten by every call, which the specification allows.
 */
static struct tm getdate_result;

/*
 * The days of each month in a year that is not a leap year.
 */
static const int month_days[MONTHS_IN_YEAR] = {
	31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
};

static int is_leap_year(int year);
static ssize_t trim_line_end(char *line, ssize_t length);
static int read_failure(FILE *file);
static int days_in_month(int year, int month);
static int open_template_file(const char *path, FILE **file);
static int find_template(FILE *file, const char *input, struct tm *parsed, unsigned *fields);
static int weekday_of_first(int year, int month);
static int choose_day_of_month(const struct tm *parsed, unsigned fields, int year, int month);
static int fill_date(const struct tm *parsed, unsigned fields, const struct tm *base, struct tm *wanted);
static void fill_time(const struct tm *parsed, unsigned fields, const struct tm *base, struct tm *wanted);
static int build_time(const struct tm *parsed, unsigned fields, struct tm *wanted);

/*
 * Converts a user-format date and time into a broken-down time.
 *
 * It returns a pointer to a static structure, or NULL with getdate_err set
 * to the number of the error.
 */
struct tm *
getdate(
	const char *input)
{
	struct tm parsed;
	struct tm wanted;
	unsigned fields;
	const char *path;
	FILE *file;
	int error;

	/* Finds the template file that DATEMSK names. */
	path = getenv("DATEMSK");
	if (path == NULL || path[0] == '\0') {
		getdate_err = 1;
		return NULL;
	}

	/* Opens the template file and checks that it is a regular file. */
	error = open_template_file(path, &file);
	if (error != 0) {
		getdate_err = error;
		return NULL;
	}

	/* Reads the input under the first template that matches it. */
	memset(&parsed, 0, sizeof(parsed));
	parsed.tm_isdst = -1;
	error = find_template(file, input, &parsed, &fields);
	if (error != 0) {
		getdate_err = error;
		return NULL;
	}

	/* Fills in what the input left out and checks the result. */
	error = build_time(&parsed, fields, &wanted);
	if (error != 0) {
		getdate_err = error;
		return NULL;
	}

	/* Publishes the result; getdate_err keeps its value on success. */
	getdate_result = wanted;

	/* Succeeded: the broken-down time. */
	return &getdate_result;
}

/* Reports whether a year of the Gregorian calendar has a February 29. */
static int
is_leap_year(
	int year)
{
	/* A year divisible by 400 is a leap year. */
	if (year % 400 == 0)
		return 1;

	/* A year divisible by 100 is not, unless it is divisible by 400. */
	if (year % 100 == 0)
		return 0;

	/* Any other year divisible by 4 is a leap year. */
	if (year % 4 == 0)
		return 1;

	/* The year is not a leap year. */
	return 0;
}

/*
 * Reports how many days a month has.
 *
 * year is the year of the structure, counted from 1900, and month is 0 for
 * January.
 */
static int
days_in_month(
	int year,
	int month)
{
	int leap;

	/* February has an extra day in a leap year. */
	leap = is_leap_year(year + 1900);
	if (month == 1 && leap != 0)
		return 29;

	/* The days of the month in an ordinary year. */
	return month_days[month];
}

/*
 * Opens the template file for reading.
 *
 * It returns 0, or the getdate error number: 2 when the file cannot be
 * opened, 3 when it cannot be examined and 4 when it is not a regular file.
 */
static int
open_template_file(
	const char *path,
	FILE **file)
{
	struct stat status;
	FILE *opened;
	int examined;
	int regular;

	/* Opens the template file. */
	opened = fopen(path, "r");
	if (opened == NULL)
		return 2;

	/* Examines the file that was opened. */
	examined = fstat(fileno(opened), &status);
	if (examined != 0) {
		fclose(opened);
		return 3;
	}

	/* Refuses a directory, a device or any other file that is not regular. */
	regular = S_ISREG(status.st_mode);
	if (regular == 0) {
		fclose(opened);
		return 4;
	}

	/* Hands the file to the caller. */
	*file = opened;

	/* Succeeded: the template file is open. */
	return 0;
}

/*
 * Tells why getline gave up: 6 for memory, 5 for a read error, else 7.
 *
 * A file that simply ended is a search that found no template, number 7.
 */
static int
read_failure(
	FILE *file)
{
	int failed;

	/* Memory ran out inside getline. */
	if (errno == ENOMEM)
		return 6;

	/* The stream reported a read error. */
	failed = ferror(file);
	if (failed != 0)
		return 5;

	/* The file ended without a match. */
	return 7;
}

/* Drops a trailing line feed and carriage return and returns the new length. */
static ssize_t
trim_line_end(
	char *line,
	ssize_t length)
{
	/* Moves the end back over the line end characters. */
	while (length > 0 && (line[length - 1] == '\n' || line[length - 1] == '\r'))
		length--;

	/* Ends the template there. */
	line[length] = '\0';

	/* The length of the template. */
	return length;
}

/*
 * Reads the template file line by line and reads the input under the first
 * line that matches all of it.  The file is closed.
 *
 * It returns 0, or the getdate error number: 5 when the file cannot be read,
 * 6 when memory ran out and 7 when no template matches.
 */
static int
find_template(
	FILE *file,
	const char *input,
	struct tm *parsed,
	unsigned *fields)
{
	char *line;
	size_t capacity;
	ssize_t length;
	const char *end;
	int error;
	int found;

	/* Reads the templates until one matches or the file ends. */
	line = NULL;
	capacity = 0;
	error = 7;
	found = 0;
	while (found == 0) {
		errno = 0;
		length = getline(&line, &capacity, file);
		if (length < 0) {
			/* The file ended, or it could not be read. */
			error = read_failure(file);
			break;
		}

		/* Drops the line end, which is not part of the template. */
		length = trim_line_end(line, length);

		/* A blank line is not a template. */
		if (length == 0)
			continue;

		/* Reads the input under this template with a fresh result. */
		memset(parsed, 0, sizeof(*parsed));
		parsed->tm_isdst = -1;
		end = __libc_strptime_fields(input, line, parsed, fields,
					     STRPTIME_GETDATE);

		/* The template matches when it used all of the input. */
		if (end != NULL && *end == '\0') {
			found = 1;
			error = 0;
		}
	}

	/* Releases the line buffer and the file. */
	free(line);
	fclose(file);

	/* Reports how the search ended. */
	return error;
}

/*
 * Finds the weekday of the first day of a month.
 *
 * year is counted from 1900 and month is 0 for January.  The weekday is 0
 * for Sunday.
 */
static int
weekday_of_first(
	int year,
	int month)
{
	struct tm first;

	/* Asks mktime for the weekday of the first, at noon to keep clear of a zone change. */
	memset(&first, 0, sizeof(first));
	first.tm_year = year;
	first.tm_mon = month;
	first.tm_mday = 1;
	first.tm_hour = 12;
	first.tm_isdst = -1;
	mktime(&first);

	/* The weekday that mktime filled in. */
	return first.tm_wday;
}

/*
 * Chooses the day of a month the input named.
 *
 * A day given is used.  Otherwise a weekday given picks the first day of the
 * month that falls on it, and with neither the day is the first.
 */
static int
choose_day_of_month(
	const struct tm *parsed,
	unsigned fields,
	int year,
	int month)
{
	int offset;

	/* A day of the month that was given. */
	if ((fields & STRPTIME_SET_MDAY) != 0)
		return parsed->tm_mday;

	/* No weekday either: the first of the month. */
	if ((fields & STRPTIME_SET_WDAY) == 0)
		return 1;

	/* The first day of the month that falls on the weekday given. */
	offset = parsed->tm_wday - weekday_of_first(year, month);
	return 1 + (offset + 7) % 7;
}

/*
 * Chooses the year, the month and the day from what the input gave and from
 * the current date.
 *
 * It returns 0, or 8 when the date does not exist.
 */
static int
fill_date(
	const struct tm *parsed,
	unsigned fields,
	const struct tm *base,
	struct tm *wanted)
{
	int year;
	int month;
	int day;
	int offset;
	int last_day;

	/* With no year, month or day given, the date is today or the next weekday given. */
	if ((fields & (STRPTIME_SET_YEAR | STRPTIME_SET_MONTH |
		       STRPTIME_SET_MDAY)) == 0) {
		if ((fields & STRPTIME_SET_WDAY) != 0) {
			offset = parsed->tm_wday - base->tm_wday;
			wanted->tm_mday = base->tm_mday + (offset + 7) % 7;
		}

		/* Succeeded: the date was left or moved forward by days. */
		return 0;
	}

	/* Takes the date from the current date until the input says otherwise. */
	year = base->tm_year;
	month = base->tm_mon;
	day = base->tm_mday;

	/* A year given replaces the current one. */
	if ((fields & STRPTIME_SET_YEAR) != 0) {
		year = parsed->tm_year;
	}

	/* A month given is its next occurrence, which is next year once it has passed. */
	if ((fields & STRPTIME_SET_MONTH) != 0) {
		month = parsed->tm_mon;
		if ((fields & STRPTIME_SET_YEAR) == 0 && month < base->tm_mon) {
			year = base->tm_year + 1;
		}
	} else if ((fields & STRPTIME_SET_YEAR) != 0) {
		/* A year with no month is the start of that year. */
		month = 0;
	}

	/* Chooses the day when the input gave a year or a month. */
	if ((fields & (STRPTIME_SET_YEAR | STRPTIME_SET_MONTH)) != 0) {
		day = choose_day_of_month(parsed, fields, year, month);
	} else {
		/* A day alone is that day of the current month. */
		day = parsed->tm_mday;
	}

	/* The date must exist; mktime would otherwise carry it into the next month. */
	last_day = days_in_month(year, month);
	if (day > last_day)
		return 8;

	/* Stores the date. */
	wanted->tm_year = year;
	wanted->tm_mon = month;
	wanted->tm_mday = day;

	/* Succeeded: the date is chosen. */
	return 0;
}

/*
 * Chooses the hour, the minute and the second from what the input gave and
 * from the current time.
 */
static void
fill_time(
	const struct tm *parsed,
	unsigned fields,
	const struct tm *base,
	struct tm *wanted)
{
	/* A second alone replaces the second of now and nothing else. */
	if ((fields & (STRPTIME_SET_HOUR | STRPTIME_SET_MINUTE)) == 0) {
		if ((fields & STRPTIME_SET_SECOND) != 0) {
			wanted->tm_sec = parsed->tm_sec;
		}

		/* The hour and the minute are those of now. */
		return;
	}

	/* An hour given is used; otherwise the hour is now. */
	if ((fields & STRPTIME_SET_HOUR) != 0) {
		wanted->tm_hour = parsed->tm_hour;
	} else {
		wanted->tm_hour = base->tm_hour;
	}

	/* A minute or second that was not given is 0. */
	wanted->tm_min = 0;
	wanted->tm_sec = 0;
	if ((fields & STRPTIME_SET_MINUTE) != 0) {
		wanted->tm_min = parsed->tm_min;
	}

	/* A second that was given. */
	if ((fields & STRPTIME_SET_SECOND) != 0) {
		wanted->tm_sec = parsed->tm_sec;
	}
}

/*
 * Builds the broken-down time that getdate returns.
 *
 * It starts from the current local time, replaces what the input gave and
 * lets mktime normalize the rest.  It returns 0, or 8 for an invalid input
 * specification.
 */
static int
build_time(
	const struct tm *parsed,
	unsigned fields,
	struct tm *wanted)
{
	struct tm base;
	struct tm *local;
	time_t now;
	time_t made;
	int error;

	/* Takes the current local time as the starting point. */
	now = time(NULL);
	local = localtime_r(&now, &base);
	if (local == NULL)
		return 8;

	/* Starts the result from the current time. */
	*wanted = base;

	/* A zone name that the local zone does not have is not accepted. */
	if ((fields & STRPTIME_UNKNOWN_ZONE) != 0)
		return 8;

	/* Chooses the date. */
	error = fill_date(parsed, fields, &base, wanted);
	if (error != 0)
		return error;

	/* Chooses the time of day. */
	fill_time(parsed, fields, &base, wanted);

	/* With no date given, an hour already past means tomorrow. */
	if ((fields & (STRPTIME_SET_YEAR | STRPTIME_SET_MONTH |
		       STRPTIME_SET_MDAY | STRPTIME_SET_WDAY)) == 0 &&
	    (fields & STRPTIME_SET_HOUR) != 0 &&
	    parsed->tm_hour < base.tm_hour) {
		wanted->tm_mday = base.tm_mday + 1;
	}

	/* A zone name that was given decides daylight saving time; otherwise mktime finds out. */
	wanted->tm_isdst = -1;
	if ((fields & STRPTIME_SET_ZONE) != 0) {
		wanted->tm_isdst = parsed->tm_isdst;
	}

	/* Normalizes the result. */
	made = mktime(wanted);
	if (made == (time_t)-1)
		return 8;

	/* Succeeded: the time is complete. */
	return 0;
}
