#!/bin/sh
# Builds and runs tests/getcwd-host-test.c (BUG-802).
#
#   sh tests/getcwd-host-test.sh [SRC [WORKDIR]]
#
# SRC is the posix.c to test (default src/libc/posix.c), WORKDIR is where the
# cut-out getcwd and the test binary go (default build/tmp/getcwd).
# The last line is `getcwd-host-test: PASS` or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=${1:-$ROOT/src/libc/posix.c}
WORK=${2:-$ROOT/build/tmp/getcwd}
mkdir -p "$WORK"

# Cuts function getcwd (the line before getcwd( is its type) out of SRC.
awk '
	$0 == "getcwd(" { print prev; on = 1 }
	on { print }
	on && /^}$/ { exit }
	{ prev = $0 }' "$SRC" > "$WORK/getcwd.inc"
test -s "$WORK/getcwd.inc" || { echo "getcwd not found"; exit 2; }

cc -Wall -Wextra -Werror -Wno-unused-variable -Wno-unused-but-set-variable -O1 -g \
	-DGETCWD_BODY="\"$WORK/getcwd.inc\"" \
	"$ROOT/tests/getcwd-host-test.c" -o "$WORK/getcwd-host-test"
cd "$WORK"
timeout 60 ./getcwd-host-test
