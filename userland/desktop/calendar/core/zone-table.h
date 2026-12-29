/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Renames the C library's generated time zone table symbols so that Calendar's
 * core carries its own copy without colliding with libc symbols.
 */

#ifndef CALENDAR_CORE_ZONE_TABLE_H
#define CALENDAR_CORE_ZONE_TABLE_H

#define __libc_tz_text ce_tz_text
#define __libc_tz_kind ce_tz_kind
#define __libc_tz_instant ce_tz_instant
#define __libc_tz_change ce_tz_change
#define __libc_tz_zone ce_tz_zone
#define __libc_tz_name ce_tz_name
#define __libc_tz_zone_count ce_tz_zone_count
#define __libc_tz_name_count ce_tz_name_count

#include "src/libc/timezone-internal.h"

#endif
