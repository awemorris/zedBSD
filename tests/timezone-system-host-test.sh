#!/bin/sh
# Builds and runs tests/timezone-system-host-test.c.
#
#   sh tests/timezone-system-host-test.sh [SRC [WORKDIR]]
#
# SRC is the posix.c to test (default src/libc/posix.c), WORKDIR is where the
# cut-out functions and the test binary go (default build/tmp/timezone-system).
# TIMEZONE_TABLE names the timezone-data.c to test (default
# src/libc/timezone-data.c).  Needs the host's zoneinfo
# (/usr/share/zoneinfo).  The last line is
# `timezone-system-host-test: PASS` or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=${1:-$ROOT/src/libc/posix.c}
WORK=${2:-$ROOT/build/tmp/timezone-system}
TABLE=${TIMEZONE_TABLE:-$ROOT/src/libc/timezone-data.c}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
SRC=$(cd "$(dirname -- "$SRC")" && pwd)/$(basename -- "$SRC")
TABLE=$(cd "$(dirname -- "$TABLE")" && pwd)/$(basename -- "$TABLE")

# Cuts the state of the zone (from enum timezone_rule_kind to the public
# daylight after struct timezone_snapshot), the forward declarations the cut functions
# need and the functions themselves, out of SRC.  A function is found by its
# name on a line of its own, the line before it being its type.
NAMES='floor_div civil_from_days days_from_civil calendar_leap_year
timezone_rule_yday timezone_is_daylight timezone_number timezone_rule_parse
timezone_name timezone_offset timezone_parse timezone_posix_valid
timezone_resolve timezone_name_valid timezone_file_read timezone_file_check
timezone_prepare timezone_update_locked tzset timezone_capture
timezone_localtime localtime_r gmtime_r timezone_acquire timezone_release
timezone_find __libc_timezone_log_localtime timezone_offset_at timezone_kind_note timezone_instant_of mktime
strftime_l strftime strftime_append strftime_number iso_week iso_weeks_in_year'
awk '
	/^enum timezone_rule_kind/ { state = 1 }
	state { print; if ($0 == "int daylight;") state = 0 }
	' "$SRC" > "$WORK/state.inc"
awk -v names="$NAMES" '
	BEGIN { n = split(names, list, " "); for (i = 1; i <= n; i++) want[list[i]] = 1 }
	# A forward declaration of one of the wanted functions.
	/^static .*;$/ {
		name = $0; sub(/\(.*/, "", name); sub(/.*[ *]/, "", name)
		if (name in want) print
	}' "$SRC" > "$WORK/forward.inc"
awk -v names="$NAMES" '
	BEGIN { n = split(names, list, " "); for (i = 1; i <= n; i++) want[list[i]] = 1 }
	on { print; if ($0 == "}") { on = 0; print "" } ; next }
	/^[a-z_0-9]+\($/ {
		name = $0; sub(/\($/, "", name)
		if (name in want) { print prev; print $0; on = 1; next }
	}
	{ prev = $0 }' "$SRC" > "$WORK/functions.inc"
test -s "$WORK/state.inc" && test -s "$WORK/functions.inc" || { echo "cut failed"; exit 2; }

{
	echo '#include <stdint.h>'
	echo '#include <sys/types.h>'
	cat "$WORK/state.inc"
	cat "$WORK/forward.inc"
	cat "$WORK/functions.inc"
} > "$WORK/cut.inc"

# The host's own conversion is built alone, without the renaming below, so
# that it is the host's localtime_r and tzset that it calls.
cc -Wall -Wextra -Werror -O1 -g -c "$ROOT/tests/timezone-system-host-ref.c" -o "$WORK/ref.o"

# The log's client, SYSLOG names the one to test: its lines carry the time the test reads.
SYSLOG=${SYSLOG:-$ROOT/src/libc/syslog.c}
for file in "$SYSLOG" "$ROOT/src/libc/syslog-expand.c"; do
	cc -Wall -Wextra -Werror -D_GNU_SOURCE -include stdarg.h -O1 -g \
		-Dsyslog=zed_syslog -Dvsyslog=zed_vsyslog -Dopenlog=zed_openlog -Dcloselog=zed_closelog -Dsetlogmask=zed_setlogmask \
		-Dlocaltime_r=zed_localtime_r -Dstrftime=zed_strftime \
		-I"$ROOT/src/libc" -c "$file" -o "$WORK/$(basename "$file" .c).o"
done

cc -Wall -Wextra -Werror -Wno-unused-function -Wno-unused-variable -Wno-unused-but-set-variable -Wno-format-truncation -O1 -g \
	-Dlocaltime_r=zed_localtime_r -Dgmtime_r=zed_gmtime_r -Dtzset=zed_tzset \
	-Dmktime=zed_mktime -Dstrftime=zed_strftime -Dstrftime_l=zed_strftime_l -Dgetenv=ref_getenv \
	-Dtzname=zed_tzname -Dtimezone=zed_timezone -Ddaylight=zed_daylight \
	-DLIBC_TIMEZONE_FILE="\"$WORK/etc-timezone\"" \
	-DTIMEZONE_CUT_INC="\"$WORK/cut.inc\"" \
	-I"$ROOT/src/libc" \
	"$ROOT/tests/timezone-system-host-test.c" "$TABLE" \
	"$WORK/ref.o" "$WORK/$(basename "$SYSLOG" .c).o" "$WORK/syslog-expand.o" -pthread -o "$WORK/timezone-system-host-test"
cd "$WORK"
timeout 600 ./timezone-system-host-test
