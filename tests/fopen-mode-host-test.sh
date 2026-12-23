#!/bin/sh
# Builds tests/fopen-mode-host-test.c over the fopen, fdopen, freopen, popen and pclose
# of src/libc/posix.c, cut out of that file, and runs it under ASan and UBSan.
#
#   sh tests/fopen-mode-host-test.sh [WORKDIR]
#
# WORKDIR defaults to a new directory under build/tmp; SRC_LIBC names another
# src/libc to test.  The last line is `fopen-mode-host-test: PASS` or `FAIL`;
# exits 1 if a check failed and 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=${SRC_LIBC:-$ROOT/src/libc}
CC=${CC:-cc}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/fopen-mode.XXXXXX")}
mkdir -p "$WORK"

: >"$WORK/functions.inc"
for name in fopen fdopen freopen popen pclose; do
	awk -v name="$name" '/^(FILE \*|int)$/ { held = $0; next }
	    held != "" && $0 == name "(" { print held; held = ""; on = 1 }
	    held != "" { held = "" }
	    on { print } on && /^}$/ { print ""; exit }' "$SRC/posix.c" >"$WORK/$name.inc"
	if [ ! -s "$WORK/$name.inc" ]; then
		echo "cannot find $name in $SRC/posix.c"
		exit 2
	fi
	cat "$WORK/$name.inc" >>"$WORK/functions.inc"
done

$CC -std=gnu11 -pthread -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -DFUNCTIONS_INC="\"$WORK/functions.inc\"" -I"$ROOT/src/libc" \
    "$ROOT/tests/fopen-mode-host-test.c" -o "$WORK/test" || exit 2
# The streams a failed check leaves open are not what is looked for.
if (cd "$WORK" && ASAN_OPTIONS=detect_leaks=0 ./test); then
	echo "fopen-mode-host-test: PASS"
	exit 0
fi
echo "fopen-mode-host-test: FAIL"
exit 1
