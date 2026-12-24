#!/bin/sh
# Builds tests/volumed-lost-host-test.c and runs it.
#
#   sh tests/volumed-lost-host-test.sh [WORKDIR]
#
# Built with the sanitizers.  Nothing is removed: without a WORKDIR a new
# directory is made under build/tmp each run, and its path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/volumed-lost.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

if ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$ROOT" \
    "$ROOT/userland/base/volumed/lost.c" \
    "$ROOT/tests/volumed-lost-host-test.c" \
    -o "$WORK/test" >"$WORK/build.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/build.log)"
	exit 1
fi

timeout 60 "$WORK/test"
