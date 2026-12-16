#!/bin/sh
# Builds src/libc/locale-db.c with the host's headers and runs
# tests/locale-path-host-test.c against it: the search of LOCPATH for the file
# of a locale.
#
#   sh tests/locale-path-host-test.sh [LOCALE_DB_C [WORKDIR]]
#
# LOCALE_DB_C defaults to the tree's file (the mutation check gives another).
# The last line is `locale-path-host-test: PASS` or `FAIL`; exits 2 if it
# cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
LOCALE_DB_C=${1:-$ROOT/src/libc/locale-db.c}
WORK=${2:-$ROOT/build/tmp/locale-path}
mkdir -p "$WORK" || exit 2
WORK=$(cd "$WORK" && pwd) || exit 2

# locale-db.h names <locale-format.h>, which the C library's headers hold; a
# directory of its own gives the host build that one header alone.
mkdir -p "$WORK/shim" || exit 2
echo "#include \"$ROOT/include/libc/locale-format.h\"" > "$WORK/shim/locale-format.h"
echo "int issetugid(void);" > "$WORK/force.h"
CFLAGS="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -include $WORK/force.h -I$WORK/shim -I$ROOT"

cc $CFLAGS -c "$LOCALE_DB_C" -o "$WORK/locale-db.o" || exit 2
cc $CFLAGS -c "$ROOT/tests/locale-path-host-test.c" -o "$WORK/test.o" || exit 2
cc "$WORK/test.o" "$WORK/locale-db.o" -o "$WORK/test" || exit 2

# A fresh directory for the files the test makes.
DATA="$WORK/data.$$"
mkdir -p "$DATA" || exit 2
if timeout 60 "$WORK/test" "$DATA"; then
	echo "locale-path-host-test: PASS"
	exit 0
fi
echo "locale-path-host-test: FAIL"
exit 1
