/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The system's time zone as Settings knows it: the list of zones it offers,
 * the rule of a zone's name, and the reading of /etc/timezone.  Nothing here
 * draws or asks the desktop, so the host tests build timezone.c alone.
 */

#ifndef SETTINGS_TIMEZONE_H
#define SETTINGS_TIMEZONE_H

#include <stddef.h>

/* The longest zone name taken, without its NUL (account-admin takes the same). */
#define SE_TIMEZONE_NAME_MAX	64

/* The file the system keeps its time zone in. */
#ifndef SE_TIMEZONE_FILE
#define SE_TIMEZONE_FILE	"/etc/timezone"
#endif

/*
 * The regions the offered zones are grouped in, in the order of the
 * buttons that choose one.
 */
enum se_timezone_region {
	SE_TIMEZONE_ASIA,
	SE_TIMEZONE_EUROPE,
	SE_TIMEZONE_AMERICAS,
	SE_TIMEZONE_OCEANIA,
	SE_TIMEZONE_AFRICA,
	SE_TIMEZONE_UTC,
	SE_TIMEZONE_REGIONS
};

/* How many zones are offered, and the most that one region holds. */
#define SE_TIMEZONES		30
#define SE_TIMEZONE_ROWS_MAX	10

/*
 * One zone offered: its Olson name (what /etc/timezone holds), the region
 * it is listed in, the English name of its city (translated when drawn),
 * and its standard offset from UTC in minutes (summer time is not kept).
 */
struct se_timezone_zone {
	const char *name;
	int region;
	const char *city;
	int offset;
};

/* The zones offered, SE_TIMEZONES of them, grouped by region in the region's order (timezone.c). */
extern const struct se_timezone_zone se_timezone_zones[SE_TIMEZONES];

int se_timezone_valid(const char *name);
int se_timezone_read(char *name, size_t size);
const char *se_timezone_guess(int language);
int se_timezone_find(const char *name);
void se_timezone_offset_text(int offset, char *text, size_t size);

#endif
