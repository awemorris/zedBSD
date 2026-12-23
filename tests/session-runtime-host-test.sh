#!/bin/sh
# Builds and runs tests/session-runtime-host-test.c under ASan and UBSan.
# Last line: PASS or FAIL.
#   sh tests/session-runtime-host-test.sh [WORKDIR]
# RUNTIME_C names another copy of the source (a mutation).  Nothing is
# removed: each run works in a new directory of WORKDIR, which defaults to
# build/tmp/session-runtime.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/session-runtime}
SOURCE=${RUNTIME_C:-$ROOT/userland/desktop/sessiond/runtime-dir.c}
mkdir -p "$WORK"
${CC:-cc} -std=c99 -O1 -g -Wall -Wextra -Werror -D_XOPEN_SOURCE=700 \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$ROOT/userland/desktop/sessiond" -DRUNTIME_SOURCE="\"$SOURCE\"" \
    "$ROOT/tests/session-runtime-host-test.c" -o "$WORK/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$WORK/test" "$WORK"
status=$?
[ "$status" -eq 0 ] || echo "FAIL (exit $status)"
exit "$status"
