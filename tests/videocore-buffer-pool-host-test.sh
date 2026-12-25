#!/bin/sh
# Builds and runs tests/videocore-buffer-pool-host-test.c, the host test of the
# VideoCore driver's buffer pool and of buffer.c's use of it.
#
#   sh tests/videocore-buffer-pool-host-test.sh [WORKDIR]
#
# Nothing is removed: the program stays in WORKDIR (default build/tmp).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/videocore-buffer-pool}
CC=${CC:-clang}
mkdir -p "$WORK"

# The test includes the two sources and runs under the sanitizers.
if ! "$CC" -std=gnu11 -O2 -Wall -Wextra -Werror -Wno-unused-parameter \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$ROOT" -I"$ROOT/include" -I"$ROOT/src" \
    "$ROOT/tests/videocore-buffer-pool-host-test.c" -o "$WORK/test"; then
	echo "the test DID NOT BUILD"
	exit 1
fi

# Reports the test's own verdict.
timeout 300 "$WORK/test"
