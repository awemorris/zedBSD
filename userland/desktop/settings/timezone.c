/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The system's time zone as Settings knows it (timezone.h): the zones it
 * offers, the rule that makes a name safe to write to /etc/timezone, the
 * reading of that file, and the zone a display language suggests.  The
 * rule is account-admin's (edit.c admin_timezone_valid) and is no wider
 * than the check of the Chromium wrapper that reads the file, so a name
 * written is always a name every reader takes.
 */

#include "timezone.h"

#include <stdio.h>
#include <string.h>

/*
 * The zones Settings offers, 30 of them, for the whole run.  Each region's
 * zones are together and the regions follow enum se_timezone_region's
 * order; no region holds more than SE_TIMEZONE_ROWS_MAX.  The offsets are
 * the standard ones, in minutes east of UTC.
 */
const struct se_timezone_zone se_timezone_zones[SE_TIMEZONES] = {
	{ "Asia/Tokyo", SE_TIMEZONE_ASIA, "Tokyo", 540 },
	{ "Asia/Seoul", SE_TIMEZONE_ASIA, "Seoul", 540 },
	{ "Asia/Shanghai", SE_TIMEZONE_ASIA, "Shanghai", 480 },
	{ "Asia/Taipei", SE_TIMEZONE_ASIA, "Taipei", 480 },
	{ "Asia/Hong_Kong", SE_TIMEZONE_ASIA, "Hong Kong", 480 },
	{ "Asia/Singapore", SE_TIMEZONE_ASIA, "Singapore", 480 },
	{ "Asia/Bangkok", SE_TIMEZONE_ASIA, "Bangkok", 420 },
	{ "Asia/Kolkata", SE_TIMEZONE_ASIA, "Kolkata", 330 },
	{ "Asia/Dubai", SE_TIMEZONE_ASIA, "Dubai", 240 },
	{ "Europe/London", SE_TIMEZONE_EUROPE, "London", 0 },
	{ "Europe/Paris", SE_TIMEZONE_EUROPE, "Paris", 60 },
	{ "Europe/Berlin", SE_TIMEZONE_EUROPE, "Berlin", 60 },
	{ "Europe/Madrid", SE_TIMEZONE_EUROPE, "Madrid", 60 },
	{ "Europe/Rome", SE_TIMEZONE_EUROPE, "Rome", 60 },
	{ "Europe/Moscow", SE_TIMEZONE_EUROPE, "Moscow", 180 },
	{ "America/New_York", SE_TIMEZONE_AMERICAS, "New York", -300 },
	{ "America/Chicago", SE_TIMEZONE_AMERICAS, "Chicago", -360 },
	{ "America/Denver", SE_TIMEZONE_AMERICAS, "Denver", -420 },
	{ "America/Los_Angeles", SE_TIMEZONE_AMERICAS, "Los Angeles", -480 },
	{ "America/Anchorage", SE_TIMEZONE_AMERICAS, "Anchorage", -540 },
	{ "Pacific/Honolulu", SE_TIMEZONE_AMERICAS, "Honolulu", -600 },
	{ "America/Toronto", SE_TIMEZONE_AMERICAS, "Toronto", -300 },
	{ "America/Mexico_City", SE_TIMEZONE_AMERICAS, "Mexico City", -360 },
	{ "America/Sao_Paulo", SE_TIMEZONE_AMERICAS, "Sao Paulo", -180 },
	{ "Australia/Sydney", SE_TIMEZONE_OCEANIA, "Sydney", 600 },
	{ "Australia/Perth", SE_TIMEZONE_OCEANIA, "Perth", 480 },
	{ "Pacific/Auckland", SE_TIMEZONE_OCEANIA, "Auckland", 720 },
	{ "Africa/Cairo", SE_TIMEZONE_AFRICA, "Cairo", 120 },
	{ "Africa/Johannesburg", SE_TIMEZONE_AFRICA, "Johannesburg", 120 },
	{ "UTC", SE_TIMEZONE_UTC, "UTC", 0 }
};

/*
 * The zone each display language suggests before the system has one, by
 * ui.language's number (0 English, 1 Japanese, 2 French, 3 Spanish, 4
 * German, 5 Chinese).
 */
static const char *const timezone_guesses[] = {
	"UTC",
	"Asia/Tokyo",
	"Europe/Paris",
	"Europe/Madrid",
	"Europe/Berlin",
	"Asia/Shanghai"
};

/*
 * Reports whether a name is one /etc/timezone may hold: 1 when it is, 0
 * otherwise.  It is 1 to SE_TIMEZONE_NAME_MAX bytes of letters, digits,
 * '/', '_', '+' and '-', does not start with '/' or '-', and has no ".."
 * and no "//" in it.
 */
int
se_timezone_valid(
	const char *name)
{
	size_t length;
	size_t i;
	char c;

	/* One byte at least, and no more than the file takes. */
	length = strlen(name);
	if (length == 0U || length > SE_TIMEZONE_NAME_MAX)
		return 0;

	/* Not an absolute path, and not an option. */
	if (name[0] == '/' || name[0] == '-')
		return 0;

	/* Each byte, a letter, a digit, or one of the four marks. */
	for (i = 0; i < length; i++) {
		c = name[i];
		if (c >= 'a' && c <= 'z')
			continue;
		if (c >= 'A' && c <= 'Z')
			continue;
		if (c >= '0' && c <= '9')
			continue;
		if (c == '/' || c == '_' || c == '+' || c == '-')
			continue;

		/* A byte the name may not hold. */
		return 0;
	}

	/* No parent directory step. */
	if (strstr(name, "..") != NULL)
		return 0;

	/* No empty component. */
	if (strstr(name, "//") != NULL)
		return 0;

	/* Reports a name that is safe to write. */
	return 1;
}

/*
 * Reads the system's zone from the first line of SE_TIMEZONE_FILE into
 * name (size bytes at least SE_TIMEZONE_NAME_MAX + 1), without the line's
 * end.  Returns 1 when a name that passes se_timezone_valid was read, and
 * 0 with an empty name when the file is missing, empty, or holds anything
 * else.
 */
int
se_timezone_read(
	char *name,
	size_t size)
{
	char line[SE_TIMEZONE_NAME_MAX + 4];
	FILE *file;
	char *got;
	size_t length;
	int valid;

	/* An empty answer until a name is read. */
	name[0] = '\0';

	/* The file, which a system that was never set does not have. */
	file = fopen(SE_TIMEZONE_FILE, "r");
	if (file == NULL)
		return 0;

	/* The first line, a few bytes longer than a name may be so that a long one is seen as long. */
	got = fgets(line, sizeof(line), file);
	fclose(file);
	if (got == NULL)
		return 0;

	/* The line's end, a line feed and a carriage return before it. */
	length = strlen(line);
	if (length > 0U && line[length - 1U] == '\n')
		line[--length] = '\0';
	if (length > 0U && line[length - 1U] == '\r')
		line[--length] = '\0';

	/* A name the rule refuses is not a zone. */
	valid = se_timezone_valid(line);
	if (!valid)
		return 0;

	/* A name that does not fit the caller's room is not read either. */
	if (length + 1U > size)
		return 0;

	/* The name. */
	memcpy(name, line, length + 1U);

	/* Succeeded: the system's zone. */
	return 1;
}

/*
 * Gives the zone a display language suggests (ui.language's number); the
 * zone of any other number is UTC.  The answer is one of the offered names.
 */
const char *
se_timezone_guess(
	int language)
{
	/* A language that has no suggestion (a negative number is a huge one as a size). */
	if ((size_t)language >= sizeof(timezone_guesses) / sizeof(timezone_guesses[0]))
		return "UTC";

	/* The language's. */
	return timezone_guesses[language];
}

/*
 * Finds a name in the zones offered.  Returns its index in
 * se_timezone_zones, or -1 when it is not offered.
 */
int
se_timezone_find(
	const char *name)
{
	int i;
	int same;

	/* Each zone offered. */
	for (i = 0; i < SE_TIMEZONES; i++) {
		same = strcmp(se_timezone_zones[i].name, name);
		if (same == 0)
			return i;
	}

	/* Not offered. */
	return -1;
}

/*
 * Writes an offset in minutes as "UTC+09:00" or "UTC-05:00" into text,
 * cut to fit size.
 */
void
se_timezone_offset_text(
	int offset,
	char *text,
	size_t size)
{
	int magnitude;
	char sign;

	/* The sign and the size of the offset; zero is written with a plus. */
	sign = '+';
	magnitude = offset;
	if (offset < 0) {
		sign = '-';
		magnitude = -offset;
	}

	/* Hours and minutes, two digits each. */
	(void)snprintf(text, size, "UTC%c%02d:%02d", sign, magnitude / 60, magnitude % 60);
}
