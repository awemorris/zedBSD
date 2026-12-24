#!/bin/sh
# Builds tests/usb-storage-removal-host-test.c and runs it.
#
#   sh tests/usb-storage-removal-host-test.sh [WORKDIR]
#
# Built with the sanitizers.  Nothing is removed: without a WORKDIR a new
# directory is made under build/tmp each run, and its path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/usb-storage-removal.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

if ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$ROOT/include" \
    "$ROOT/tests/usb-storage-removal-host-test.c" \
    -o "$WORK/test" >"$WORK/build.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/build.log)"
	exit 1
fi

timeout 60 "$WORK/test"
