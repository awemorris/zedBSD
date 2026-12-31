#!/bin/sh
# Checks tests/userfs-hw-test.c itself on the host: it is built with the host's
# compiler and userfs-sample's record, and run on a plain directory in place
# of a mount.  The items that need a daemon are skipped.  With -k nothing is
# removed by the test; the recovery of userfs-sample removes its own cache files.
#
#   sh tests/userfs-hw-test.sh host <directory>
#
# <directory> must exist; new directories are made in it.  On a zedBSD machine
# the program is run as userfs-hw-test -s userfs-sample -S <source> -c <cache>
# <mount point>.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

if [ $# -ne 2 ] || [ "$1" != host ] || [ ! -d "$2" ]; then
	echo "usage: sh $0 host <directory>" >&2
	exit 2
fi
directory=$(cd "$2" && pwd)

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$ROOT" || exit 1
mkdir -p build/tmp
WORK=$(mktemp -d "$ROOT/build/tmp/userfs-hw.XXXXXX") || exit 1
echo "work directory: $WORK"

MIN_CHECKS=200

fail()
{
	echo "userfs-hw-test.sh: FAIL"
	exit 1
}

cc -std=gnu11 -O1 -g -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE \
    -o "$WORK/userfs-hw-test" tests/userfs-hw-test.c userland/base/userfs-sample/journal.c || fail

TMPDIR="$WORK" timeout 300 "$WORK/userfs-hw-test" -k "$directory" >"$WORK/run.log" 2>&1
status=$?
grep -m20 '^FAIL' "$WORK/run.log"
tail -3 "$WORK/run.log"
checks=$(sed -n 's/^checks: //p' "$WORK/run.log")
[ "$status" -eq 0 ] || fail
tail -1 "$WORK/run.log" | grep -q '^userfs-hw-test: PASS' || fail
[ "${checks:-0}" -ge "$MIN_CHECKS" ] || fail
echo "userfs-hw-test.sh: PASS"
