#!/bin/sh
# Builds ex, mailx and pax for the host and runs
# tests/stdio-eof-tty-host-test.py against them: an end of file typed at a
# question answers that question only, and the program goes on.  At the
# questions of mailx the interrupt key is typed too.
#
#   sh tests/stdio-eof-tty-host-test.sh [WORKDIR]
#
# Environment:
#   EX_LINE_C=FILE  the ex-line.c to test (userland/base/vi/ex-line.c)
#   COLLECT_C=FILE  the collect.c of mailx to test (userland/base/mailx/collect.c)
#   PAX_C=FILE      the main.c of pax to test (userland/base/pax/main.c)
#
# The host's C library has to keep the end-of-file indicator, as zedBSD's does.
# mailx is built to hand its messages to a script that only keeps them in
# WORKDIR (default build/tmp/stdio-eof-tty): no mail is sent.  The last line is
# `stdio-eof-tty-host-test: PASS` or `FAIL` (exit 1); exits 2 if it cannot
# build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/stdio-eof-tty}
EX_LINE_C=${EX_LINE_C:-$ROOT/userland/base/vi/ex-line.c}
COLLECT_C=${COLLECT_C:-$ROOT/userland/base/mailx/collect.c}
PAX_C=${PAX_C:-$ROOT/userland/base/pax/main.c}
NAME=stdio-eof-tty-host-test
mkdir -p "$WORK" || exit 2
WORK=$(cd "$WORK" && pwd) || exit 2
cd "$ROOT" || exit 2

# sources PACKAGE LEFT-OUT: the sources a package's Makefile names, less one.
sources() {
	grep -oE 'userland/base/[a-z]+/[a-z-]+\.c' "userland/base/$1/Makefile" | sort -u | grep -vx "userland/base/$1/$2"
}

# build PROGRAM PACKAGE LEFT-OUT FILE FLAGS...: builds a package with FILE in the place of one source.
build() {
	program=$1
	package=$2
	left_out=$3
	file=$4
	shift 4
	cc -std=gnu11 -O1 -g -w -D_GNU_SOURCE -I. "-Iuserland/base/$package" -idirafter include/libc "$@" \
		$(sources "$package" "$left_out") "$file" -o "$WORK/$program"
}
build ex vi ex-line.c "$EX_LINE_C" || exit 2
build pax pax main.c "$PAX_C" || exit 2
build mailx mailx collect.c "$COLLECT_C" "-DMAILX_DELIVER_PATH=\"$WORK/deliver\"" || exit 2

# What mailx runs in the place of the program that delivers mail.
printf '#!/bin/sh\ncat >"%s/delivered"\n' "$WORK" >"$WORK/deliver" || exit 2
chmod 755 "$WORK/deliver" || exit 2

if timeout 120 /usr/bin/python3 -I "$ROOT/tests/$NAME.py" "$WORK"; then
	echo "$NAME: PASS"
	exit 0
fi
echo "$NAME: FAIL"
exit 1
