#!/bin/sh
# Builds and runs tests/system-process-file-host-test.c together with
# src/kern/dev/system-process-file-logic.c and src/kern/dev/system-process-file.c.
#
#   sh tests/system-process-file-host-test.sh [WORKDIR]
#
# Last line: system-process-file-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-cc}

mkdir -p "$ROOT/build/tmp" || exit 1
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/system-process-file.XXXXXX")}
mkdir -p "$WORK" || exit 1

flags="-std=c99 -O1 -g -Wall -Wextra -Werror -I$ROOT/include -I$ROOT/src"
source_flag=
if [ -n "${SYSTEM_PROCESS_FILE_C:-}" ]; then
	source_flag="-DSYSTEM_PROCESS_FILE_C=\"$SYSTEM_PROCESS_FILE_C\""
fi

"$CC" $flags $source_flag \
	"$ROOT/src/kern/dev/system-process-file-logic.c" \
	"$ROOT/tests/system-process-file-host-test.c" \
	-o "$WORK/test" || {
	echo "system-process-file-host-test: FAIL (build)"
	exit 1
}

if ! "$WORK/test"; then
	echo "system-process-file-host-test: FAIL"
	exit 1
fi
