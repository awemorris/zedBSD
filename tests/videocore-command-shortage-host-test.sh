#!/bin/sh
# Builds and runs tests/videocore-command-shortage-host-test.c, the host test of
# the VideoCore driver's queued command submit while there is no memory.
#
#   sh tests/videocore-command-shortage-host-test.sh [WORKDIR]
#
# Nothing is removed: the program stays in WORKDIR (default build/tmp).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/videocore-command-shortage}
CC=${CC:-clang}
mkdir -p "$WORK"

# The test includes the driver's sources and runs under the sanitizers.
if ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter \
    -ffunction-sections -fdata-sections -Wl,--gc-sections -pthread \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$ROOT" -I"$ROOT/include" -I"$ROOT/src" \
    "$ROOT/tests/videocore-command-shortage-host-test.c" -o "$WORK/test"; then
	echo "the test DID NOT BUILD"
	exit 1
fi

# Reports the test's own verdict.
ASAN_OPTIONS=detect_leaks=1 timeout 300 "$WORK/test"
