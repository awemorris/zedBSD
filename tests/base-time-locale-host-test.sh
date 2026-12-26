#!/bin/sh
# Builds date, pr, ar, who and at on the host and verifies that their
# formatted timestamps honor LC_TIME in C, C.UTF-8 and ja_JP.UTF-8 locales.
#
#   sh tests/base-time-locale-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp" || exit 2
if [ $# -ge 1 ]; then
	WORK=$1
	mkdir -p "$WORK" || exit 2
else
	WORK=$(mktemp -d "$ROOT/build/tmp/base-time-locale.XXXXXX") || exit 2
fi
WORK=$(cd "$WORK" && pwd) || exit 2
export TMPDIR="$WORK"
BIN="$WORK/bin"
mkdir -p "$BIN" "$WORK/spool" || exit 2
chmod 700 "$WORK/spool" || exit 2

CC=${CC:-cc}
FLAGS="-O1 -Wall -Wextra -Werror -D_GNU_SOURCE -I$ROOT -I$ROOT/userland/base/common -include $ROOT/tests/host-getprogname.h"
CMD="$ROOT/userland/base/common/command.c"

$CC $FLAGS "$ROOT/userland/base/date/main.c" "$CMD" -o "$BIN/date" || exit 2
$CC $FLAGS "$ROOT/userland/base/pr/main.c" "$CMD" -o "$BIN/pr" || exit 2
$CC $FLAGS "$ROOT/userland/base/ar/main.c" "$ROOT/userland/base/cc/lib/zc_args.c" "$ROOT/userland/base/common/archive.c" "$ROOT/userland/base/common/archive_index.c" "$ROOT/userland/base/common/elf_symbols.c" "$CMD" -o "$BIN/ar" || exit 2
$CC $FLAGS "$ROOT/userland/base/who/main.c" "$CMD" -o "$BIN/who" || exit 2
$CC $FLAGS -DAT_SPOOL="\"$WORK/spool\"" -DAT_ALLOW="\"$WORK/at.allow\"" -DAT_DENY="\"$WORK/at.deny\"" "$ROOT/userland/base/at/main.c" "$ROOT/userland/base/at/timespec.c" "$ROOT/userland/base/common/allow.c" -o "$BIN/at" || exit 2

# Build a small helper to write one synthetic utmpx record for who.
cat > "$WORK/mkutmp.c" << 'EOF'
#include <stdio.h>
#include <string.h>
#include <utmpx.h>
int main(int argc, char **argv) {
	struct utmpx rec;
	FILE *fp;
	if (argc != 2) return 2;
	memset(&rec, 0, sizeof(rec));
	rec.ut_type = USER_PROCESS;
	rec.ut_pid = 1234;
	strcpy(rec.ut_user, "alice");
	strcpy(rec.ut_line, "tty1");
	rec.ut_tv.tv_sec = 1768480496;
	fp = fopen(argv[1], "wb");
	if (fp == NULL) return 1;
	if (fwrite(&rec, sizeof(rec), 1, fp) != 1) return 1;
	fclose(fp);
	return 0;
}
EOF
$CC $FLAGS "$WORK/mkutmp.c" -o "$BIN/mkutmp" || exit 2

# Prepare test fixtures at a fixed UTC timestamp: 2026-01-15 12:34:56 UTC (1768480496).
TS=1768480496
printf "hello\n" > "$WORK/f.txt"
TZ=UTC touch -d "@$TS" "$WORK/f.txt"
"$BIN/ar" rcsU "$WORK/a.a" "$WORK/f.txt" || exit 2
"$BIN/mkutmp" "$WORK/utmp" || exit 2
: > "$WORK/at.deny"
UID_NUM=$(id -u)
printf "echo hi\n" > "$WORK/spool/$TS.$UID_NUM.1.a"

bad=0
all=0
check_contains() {
	name=$1
	want=$2
	got=$3
	all=$((all + 1))
	case "$got" in
	*"$want"*) ;;
	*)
		bad=$((bad + 1))
		echo "FAIL $name: want substring [$want] in [$got]"
		;;
	esac
}

for loc in C C.UTF-8 ja_JP.UTF-8; do
	want_date=$(TZ=UTC LC_ALL="$loc" /bin/date -d "@$TS" "+%a %b %e %H:%M:%S %Z %Y")
	want_pr=$(TZ=UTC LC_ALL="$loc" /bin/date -d "@$TS" "+%b %e %H:%M %Y")
	want_who=$(TZ=UTC LC_ALL="$loc" /bin/date -d "@$TS" "+%b %e %H:%M")
	want_at=$(TZ=UTC LC_ALL="$loc" /bin/date -d "@$TS" "+%a %b %e %T %Y")

	got_date=$(TZ=UTC LC_ALL="$loc" "$BIN/date" -d "@$TS")
	got_pr=$(TZ=UTC LC_ALL="$loc" "$BIN/pr" "$WORK/f.txt" | sed -n '3p')
	got_ar=$(TZ=UTC LC_ALL="$loc" "$BIN/ar" -tv "$WORK/a.a")
	got_who=$(TZ=UTC LC_ALL="$loc" "$BIN/who" "$WORK/utmp")
	got_at=$(TZ=UTC LC_ALL="$loc" "$BIN/at" -l)

	check_contains "date-$loc" "$want_date" "$got_date"
	check_contains "pr-$loc" "$want_pr" "$got_pr"
	check_contains "ar-$loc" "$want_pr" "$got_ar"
	check_contains "who-$loc" "$want_who" "$got_who"
	check_contains "at-$loc" "$want_at" "$got_at"
done

# Sanity check that ja_JP.UTF-8 actually differs from C on this host.
c_date=$(TZ=UTC LC_ALL=C "$BIN/date" -d "@$TS")
ja_date=$(TZ=UTC LC_ALL=ja_JP.UTF-8 "$BIN/date" -d "@$TS")
all=$((all + 1))
if [ "$c_date" = "$ja_date" ]; then
	bad=$((bad + 1))
	echo "FAIL locale-diff: C and ja_JP.UTF-8 produced identical date [$c_date]"
fi

# Guard cases: behavior that must remain unchanged across locales.
# 1. LC_ALL=C produces exact POSIX ASCII month/day names.
check_contains "guard-c-ascii" "Thu Jan 15 12:34:56 UTC 2026" "$(TZ=UTC LC_ALL=C "$BIN/date" -d "@$TS")"
# 2. LANG=ja_JP.UTF-8 with LC_TIME=C keeps POSIX time format.
check_contains "guard-lc-time-c" "Thu Jan 15 12:34:56 UTC 2026" "$(TZ=UTC env -u LC_ALL LANG=ja_JP.UTF-8 LC_TIME=C "$BIN/date" -d "@$TS")"
# 3. Non-localized numeric formats and non-verbose/headerless outputs stay identical.
iso_c=$(TZ=UTC LC_ALL=C "$BIN/date" -u -d "@$TS" "+%Y-%m-%dT%H:%M:%SZ")
iso_ja=$(TZ=UTC LC_ALL=ja_JP.UTF-8 "$BIN/date" -u -d "@$TS" "+%Y-%m-%dT%H:%M:%SZ")
all=$((all + 1))
if [ "$iso_c" != "$iso_ja" ] || [ "$iso_c" != "2026-01-15T12:34:56Z" ]; then
	bad=$((bad + 1))
	echo "FAIL guard-iso: C=[$iso_c] ja=[$iso_ja]"
fi
ar_c=$(TZ=UTC LC_ALL=C "$BIN/ar" -t "$WORK/a.a")
ar_ja=$(TZ=UTC LC_ALL=ja_JP.UTF-8 "$BIN/ar" -t "$WORK/a.a")
all=$((all + 1))
if [ "$ar_c" != "$ar_ja" ] || [ "$ar_c" != "f.txt" ]; then
	bad=$((bad + 1))
	echo "FAIL guard-ar-t: C=[$ar_c] ja=[$ar_ja]"
fi
pr_c=$(TZ=UTC LC_ALL=C "$BIN/pr" -t "$WORK/f.txt")
pr_ja=$(TZ=UTC LC_ALL=ja_JP.UTF-8 "$BIN/pr" -t "$WORK/f.txt")
all=$((all + 1))
if [ "$pr_c" != "$pr_ja" ] || [ "$pr_c" != "hello" ]; then
	bad=$((bad + 1))
	echo "FAIL guard-pr-t: C=[$pr_c] ja=[$pr_ja]"
fi

if [ "$bad" -ne 0 ]; then
	echo "base-time-locale-host-test: FAIL ($bad/$all)"
	exit 1
fi
echo "base-time-locale-host-test: PASS ($all/$all)"
exit 0
