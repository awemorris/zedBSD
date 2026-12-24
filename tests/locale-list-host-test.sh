#!/bin/sh
# Builds userland/base/locale/main.c with the host's compiler and checks the
# names `locale -a` writes: the built-in locales, and the entries of the
# directory LOCPATH names that hold a record.
#
#   sh tests/locale-list-host-test.sh [MAIN_C [WORKDIR]]
#
# MAIN_C defaults to the tree's file and WORKDIR to build/tmp/locale-list.
# Each run makes its locale directories anew under WORKDIR.  The expected
# output is derived by hand from the description of -a in locale.1.  The last
# line is `locale-list-host-test: PASS` or `FAIL`; exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
MAIN_C=${1:-$ROOT/userland/base/locale/main.c}
WORK=${2:-$ROOT/build/tmp/locale-list}
mkdir -p "$WORK" || exit 2
WORK=$(cd "$WORK" && pwd) || exit 2
cc -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -I"$ROOT" -include "$ROOT/tests/host-getprogname.h" \
	"$MAIN_C" "$ROOT/userland/base/common/command.c" -o "$WORK/locale" || exit 2

# a holds a record, b only translations, c is a record in the older form, s
# holds a link to a record and t is a link to one.
data=$WORK/data.$$
empty=$WORK/empty.$$
mkdir -p "$data/a" "$data/b/LC_MESSAGES" "$data/s" "$empty" || exit 2
: > "$data/a/locale.zloc"
: > "$data/b/LC_MESSAGES/x.mo"
: > "$data/c"
ln -s ../a/locale.zloc "$data/s/locale.zloc" || exit 2
ln -s c "$data/t" || exit 2

failures=0

# check NAME EXPECTED DIRECTORY: compares what -a writes with LOCPATH set.
check() {
	actual=$(LOCPATH="$3" timeout 20 "$WORK/locale" -a 2>&1)
	if [ "$actual" = "$2" ]; then
		echo "PASS $1"
	else
		echo "FAIL $1: expected [$2] got [$actual]"
		failures=$((failures + 1))
	fi
}

check "only entries with a record" "C
C.UTF-8
POSIX
a
c" "$data"
check "a directory with no entry" "C
C.UTF-8
POSIX" "$empty"

if [ "$failures" -eq 0 ]; then
	echo "locale-list-host-test: PASS"
	exit 0
fi
echo "locale-list-host-test: FAIL ($failures)"
exit 1
