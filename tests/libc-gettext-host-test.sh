#!/bin/sh
# Builds src/libc/locale.c, src/libc/locale-db.c and src/libc/catalog.c for the
# host and runs tests/libc-gettext-host-test.c (and the fstat of tests/libc-gettext-host-stub.c) against them.
#
#   sh tests/libc-gettext-host-test.sh [LOCALE_C [WORKDIR [CATALOG_C]]]
#
# LOCALE_C and CATALOG_C can be given (the mutation check does) and default to
# the tree's files.  Every public name the three files define is changed to
# zed_<name> so that the host's C library is left alone.  The test program runs
# three times: for the gettext family, for NLSPATH (the cache of message
# catalogs in locale.c holds 16 files, too few for both sets) and for the
# catalogs that are not there, with a directory of catalogs of its own for each
# run of the script; the checks and the failures of the runs are added.  The last line is
# `libc-gettext-host-test: PASS` or `FAIL`; exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
LOCALE_C=${1:-$ROOT/src/libc/locale.c}
WORK=${2:-$ROOT/build/tmp/libc-gettext}
CATALOG_C=${3:-$ROOT/src/libc/catalog.c}
LOCALE_DB_C=$ROOT/src/libc/locale-db.c
mkdir -p "$WORK" || exit 2
# The default path of catopen is a directory of the test, so it needs an absolute name.
WORK=$(cd "$WORK" && pwd) || exit 2
CFLAGS="-std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-function -fno-builtin -fno-pie -nostdinc -isystem $ROOT/include/libc -I$ROOT/include -I$ROOT -I$ROOT/src/libc -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64"
DEFAULT_PATH="$WORK/catalogs/def/%L/%N.cat"

cc $CFLAGS -c "$LOCALE_C" -o "$WORK/locale-plain.o" || exit 2
cc $CFLAGS -c "$LOCALE_DB_C" -o "$WORK/locale-db-plain.o" || exit 2
cc $CFLAGS -c "$CATALOG_C" -o "$WORK/catalog-plain.o" || exit 2
defs=
for name in $(nm --defined-only -g "$WORK/locale-plain.o" "$WORK/locale-db-plain.o" "$WORK/catalog-plain.o" | awk 'NF == 3 { print $3 }' | sort -u); do
	defs="$defs -D$name=zed_$name"
done
# The test counts the catalogs locale.c tries to open.
cc $CFLAGS $defs -Dopen=zed_test_locale_open -c "$LOCALE_C" -o "$WORK/locale.o" || exit 2
# locale-db.c asks fstat whether a record is a regular file; the host's struct stat is not the library's.
cc $CFLAGS $defs -Dfstat=zed_test_fstat -c "$LOCALE_DB_C" -o "$WORK/locale-db.o" || exit 2
cc $CFLAGS -c "$ROOT/tests/libc-gettext-host-stub.c" -o "$WORK/stub.o" || exit 2
# catopen opens with the library's flag values, which the test translates for the host.
cc $CFLAGS $defs -Dopen=zed_test_open "-DCATALOG_DEFAULT_PATH=\"$DEFAULT_PATH\"" -c "$CATALOG_C" -o "$WORK/catalog.o" || exit 2
# The test itself uses the host's headers.
cc -std=gnu11 -O1 -g -Wall -Wextra -I"$ROOT" -c "$ROOT/tests/libc-gettext-host-test.c" -o "$WORK/test.o" || exit 2
cc -no-pie "$WORK/test.o" "$WORK/stub.o" "$WORK/locale.o" "$WORK/locale-db.o" "$WORK/catalog.o" -Wl,--unresolved-symbols=ignore-all -o "$WORK/test" || exit 2

status=0
checks=0
failed=0
for mode in gettext nlspath missing; do
	if [ "$mode" = gettext ]; then
		"$WORK/test" "$WORK/catalogs" > "$WORK/run-$mode.log" 2>&1
	elif [ "$mode" = missing ]; then
		"$WORK/test" "$WORK/missing.$$" missing > "$WORK/run-$mode.log" 2>&1
	else
		"$WORK/test" "$WORK/catalogs" nlspath > "$WORK/run-$mode.log" 2>&1
	fi
	rc=$?
	cat "$WORK/run-$mode.log"
	if [ "$rc" -ne 0 ]; then
		status=1
	fi
	line=$(grep ': [0-9]* checks, [0-9]* failed$' "$WORK/run-$mode.log" | tail -1)
	if [ -z "$line" ]; then
		status=1
		continue
	fi
	checks=$((checks + $(echo "$line" | sed 's/.*: \([0-9]*\) checks.*/\1/')))
	failed=$((failed + $(echo "$line" | sed 's/.* \([0-9]*\) failed$/\1/')))
done
echo "libc-gettext-host-test: $checks checks, $failed failed"
if [ "$status" -eq 0 ] && [ "$failed" -eq 0 ]; then
	echo "libc-gettext-host-test: PASS"
	exit 0
fi
echo "libc-gettext-host-test: FAIL"
exit 1
