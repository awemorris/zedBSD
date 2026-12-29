/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Lookup tables mapping between Windows time zone names and IANA time zone
 * names (windows-zones.c, generated from CLDR windowsZones.xml).
 */

#ifndef CALENDAR_CORE_WINDOWS_ZONES_H
#define CALENDAR_CORE_WINDOWS_ZONES_H

#include <stddef.h>

/*
 * One row of a sorted lookup table between Windows and IANA time zone names.
 */
struct ce_windows_zone_row {
	const char *key;
	const char *value;
};

/*
 * Windows-to-IANA mapping from CLDR territory "001", sorted in ASCII
 * case-insensitive key order.
 */
extern const struct ce_windows_zone_row ce_windows_to_iana[];
extern const size_t ce_windows_to_iana_count;

/*
 * IANA-to-Windows mapping across all CLDR territories, sorted in ASCII
 * case-insensitive key order.
 */
extern const struct ce_windows_zone_row ce_iana_to_windows[];
extern const size_t ce_iana_to_windows_count;

#endif
