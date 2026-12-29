#!/bin/sh
# Builds and runs tests/calendar-zone-host-test.c over Calendar core's time
# zone implementation, comparing every built-in zone against the tree's libc
# time zone logic cut out of src/libc/posix.c.
#
#   sh tests/calendar-zone-host-test.sh [OUTDIR]
#
# The last line is `calendar-zone: PASS` or `calendar-zone: FAIL (N)`.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/calendar-zone}
CC=${CC:-cc}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)

POSIX_SRC=$ROOT/src/libc/posix.c
LIBC_TABLE=$ROOT/src/libc/timezone-data.c

# Cuts the tree's libc time zone state, forward declarations and functions out
# of src/libc/posix.c so the test compares Calendar core directly against libc.
NAMES='floor_div civil_from_days days_from_civil calendar_leap_year
timezone_rule_yday timezone_is_daylight timezone_number timezone_rule_parse
timezone_name timezone_offset timezone_parse timezone_posix_valid
timezone_resolve timezone_name_valid timezone_file_read timezone_file_check
timezone_prepare timezone_update_locked tzset timezone_capture
timezone_localtime localtime_r gmtime_r timezone_acquire timezone_release
timezone_find __libc_timezone_log_localtime timezone_offset_at timezone_kind_note timezone_instant_of mktime'

awk '
	/^enum timezone_rule_kind/ { state = 1 }
	state { print; if ($0 == "int daylight;") state = 0 }
	' "$POSIX_SRC" > "$WORK/state.inc"
awk -v names="$NAMES" '
	BEGIN { n = split(names, list, " "); for (i = 1; i <= n; i++) want[list[i]] = 1 }
	/^static .*;$/ {
		name = $0; sub(/\(.*/, "", name); sub(/.*[ *]/, "", name)
		if (name in want) print
	}' "$POSIX_SRC" > "$WORK/forward.inc"
awk -v names="$NAMES" '
	BEGIN { n = split(names, list, " "); for (i = 1; i <= n; i++) want[list[i]] = 1 }
	on { print; if ($0 == "}") { on = 0; print "" } ; next }
	/^[a-z_0-9]+\($/ {
		name = $0; sub(/\($/, "", name)
		if (name in want) { print prev; print $0; on = 1; next }
	}
	{ prev = $0 }' "$POSIX_SRC" > "$WORK/functions.inc"
test -s "$WORK/state.inc" && test -s "$WORK/functions.inc" || { echo "calendar-zone: FAIL (cut)"; exit 2; }

{
	echo '#include <stdint.h>'
	echo '#include <sys/types.h>'
	cat "$WORK/state.inc"
	cat "$WORK/forward.inc"
	cat "$WORK/functions.inc"
} > "$WORK/libc-tz.inc"

cat > "$WORK/libc-ref.c" << 'EOF'
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "timezone-internal.h"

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

static unsigned secure_execution;
static const char *zed_ref_tz_value;

static char *
zed_ref_getenv(const char *name)
{
	if (strcmp(name, "TZ") == 0)
		return (char *)zed_ref_tz_value;
	return NULL;
}

#include LIBC_TZ_INC

unsigned int
zed_ref_name_count(void)
{
	return __libc_tz_name_count;
}

const char *
zed_ref_name_at(unsigned int index)
{
	return __libc_tz_text + __libc_tz_name[index].name;
}

unsigned int
zed_ref_zone_index(unsigned int name_index)
{
	return __libc_tz_name[name_index].zone;
}

unsigned int
zed_ref_zone_count(void)
{
	return __libc_tz_zone_count;
}

void
zed_ref_zone_info(
	unsigned int zone_index,
	uint32_t *rule_from,
	unsigned int *first,
	unsigned int *count)
{
	*rule_from = __libc_tz_zone[zone_index].rule_from;
	*first = __libc_tz_zone[zone_index].first;
	*count = __libc_tz_zone[zone_index].count;
}

uint32_t
zed_ref_instant_at(unsigned int pos)
{
	return __libc_tz_instant[pos];
}

int
zed_ref_clock(
	const char *tz_name,
	int64_t instant,
	int *year,
	int *month,
	int *day,
	int *hour,
	int *minute,
	int *second,
	int *east)
{
	time_t value;
	struct tm tm_val;

	zed_ref_tz_value = tz_name;
	value = (time_t)instant;
	if (zed_localtime_r(&value, &tm_val) == NULL)
		return 0;

	*year = tm_val.tm_year + 1900;
	*month = tm_val.tm_mon + 1;
	*day = tm_val.tm_mday;
	*hour = tm_val.tm_hour;
	*minute = tm_val.tm_min;
	*second = tm_val.tm_sec;
	*east = (int)tm_val.tm_gmtoff;
	return 1;
}
EOF

SAN='-fsanitize=address,undefined -fno-sanitize-recover=all'
CFLAGS='-std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -O1 -g'

# Compiles the cut-out libc reference and its unaltered timezone-data.c table.
$CC -Wall -Wextra -Werror -Wno-unused-function -Wno-unused-variable -Wno-unused-but-set-variable \
	-O1 -g $SAN \
	-Dlocaltime_r=zed_localtime_r -Dgmtime_r=zed_gmtime_r -Dtzset=zed_tzset \
	-Dmktime=zed_mktime -Dgetenv=zed_ref_getenv \
	-Dtzname=zed_tzname -Dtimezone=zed_timezone -Ddaylight=zed_daylight \
	-DLIBC_TIMEZONE_FILE="\"$WORK/etc-timezone\"" \
	-DLIBC_TZ_INC="\"$WORK/libc-tz.inc\"" \
	-I"$ROOT/src/libc" \
	-c "$WORK/libc-ref.c" -o "$WORK/libc-ref.o"
$CC $CFLAGS $SAN -I"$ROOT/src/libc" -c "$LIBC_TABLE" -o "$WORK/libc-tz-data.o"

# Compiles Calendar core's time zone sources and the host test strictly.
CORE=$ROOT/userland/desktop/calendar/core
$CC $CFLAGS $SAN -I"$ROOT" -c "$CORE/zone.c" -o "$WORK/zone.o"
$CC $CFLAGS $SAN -I"$ROOT" -c "$CORE/zone-data.c" -o "$WORK/zone-data.o"
$CC $CFLAGS $SAN -I"$ROOT" -c "$CORE/windows-zones.c" -o "$WORK/windows-zones.o"
$CC $CFLAGS $SAN -I"$ROOT" -c "$ROOT/tests/calendar-zone-host-test.c" -o "$WORK/test.o"

$CC $CFLAGS $SAN \
	"$WORK/test.o" "$WORK/zone.o" "$WORK/zone-data.o" "$WORK/windows-zones.o" \
	"$WORK/libc-ref.o" "$WORK/libc-tz-data.o" \
	-pthread -o "$WORK/calendar-zone-host-test"

timeout 60 "$WORK/calendar-zone-host-test"
