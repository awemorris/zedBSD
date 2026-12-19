#!/bin/sh
# Builds and runs tests/ls-time-host-test.c.
#
#   sh tests/ls-time-host-test.sh [SRC [WORKDIR]]
#
# SRC is the ls main.c to test (default userland/base/ls/main.c), WORKDIR is
# where the cut-out function and the test binary go (default
# build/tmp/ls-time).  Needs the host's zoneinfo (/usr/share/zoneinfo).  The
# last line is `ls-time-host-test: PASS` or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=${1:-$ROOT/userland/base/ls/main.c}
WORK=${2:-$ROOT/build/tmp/ls-time}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
SRC=$(cd "$(dirname -- "$SRC")" && pwd)/$(basename -- "$SRC")

# Cuts the function ls_time out of SRC.  A function is found by its name on
# a line of its own, the line before it being its type, and it ends at the
# first line that is a closing brace alone.
awk '
	on { print; if ($0 == "}") { on = 0 } ; next }
	$0 == "ls_time(" { print prev; print $0; on = 1; next }
	{ prev = $0 }' "$SRC" > "$WORK/cut.inc"
test -s "$WORK/cut.inc" || { echo "cut failed"; exit 2; }

cc -Wall -Wextra -Werror -O1 -g \
	-DLS_TIME_CUT_INC="\"$WORK/cut.inc\"" \
	"$ROOT/tests/ls-time-host-test.c" -o "$WORK/ls-time-host-test"
cd "$WORK"
timeout 60 ./ls-time-host-test
