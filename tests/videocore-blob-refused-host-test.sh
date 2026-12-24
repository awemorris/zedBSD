#!/bin/sh
# Builds and runs tests/videocore-blob-refused-host-test.c, the host test of the
# line the VideoCore render device logs for a refused blob allocation.
#
#   sh tests/videocore-blob-refused-host-test.sh [WORKDIR]
#
# Nothing is removed: the program stays in WORKDIR (default build/tmp).
# The test includes render-device.c; --gc-sections drops the parts of the
# driver no case reaches, so their collaborators need no stand-in.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/videocore-blob-refused}
CC=${CC:-clang}
mkdir -p "$WORK"

# The test runs under the sanitizers.
if ! "$CC" -std=gnu11 -O1 -Wall -Wextra -Werror -Wno-unused-parameter \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$ROOT" -I"$ROOT/include" -I"$ROOT/src" \
    "$ROOT/tests/videocore-blob-refused-host-test.c" -o "$WORK/test"; then
	echo "the test DID NOT BUILD"
	exit 1
fi

# Reports the test's own verdict.
timeout 300 "$WORK/test"
