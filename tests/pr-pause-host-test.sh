#!/bin/sh
# Builds pr for the host and runs tests/pr-pause-host-test.py against it: pr -p
# waits at every page of a terminal, also after an end of file was typed at a
# page before.
#
#   sh tests/pr-pause-host-test.sh [PR_C [WORKDIR]]
#
# PR_C is the main.c to test (default userland/base/pr/main.c), WORKDIR is
# where the program goes (default build/tmp/pr-pause).  The host's C library
# has to keep the end-of-file indicator, as zedBSD's does.  The last line is
# `pr-pause-host-test: PASS` or `FAIL` (exit 1); exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
PR_C=${1:-$ROOT/userland/base/pr/main.c}
WORK=${2:-$ROOT/build/tmp/pr-pause}
mkdir -p "$WORK" || exit 2
cc -std=gnu11 -Wall -Wextra -D_GNU_SOURCE -I"$ROOT" -I"$ROOT/userland/base/pr" "$PR_C" -o "$WORK/pr" || exit 2
if timeout 120 /usr/bin/python3 -I "$ROOT/tests/pr-pause-host-test.py" "$WORK/pr" "$WORK/text"; then
	echo "pr-pause-host-test: PASS"
	exit 0
fi
echo "pr-pause-host-test: FAIL"
exit 1
