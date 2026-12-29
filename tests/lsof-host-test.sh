#!/bin/sh
# Builds and runs tests/lsof-host-test.c together with userland/base/lsof/main.c
# and userland/base/common/procfile.c.
#
#   sh tests/lsof-host-test.sh [WORKDIR]
#
# Last line: lsof-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-cc}

mkdir -p "$ROOT/build/tmp" || exit 1
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/lsof-host-test.XXXXXX")}
mkdir -p "$WORK" || exit 1

flags="-std=c99 -O1 -g -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L -I$ROOT -I$ROOT/include"

"$CC" $flags \
	"$ROOT/userland/base/common/procfile.c" \
	"$ROOT/tests/lsof-host-test.c" \
	-o "$WORK/test" || {
	echo "lsof-host-test: FAIL (build)"
	exit 1
}

if ! "$WORK/test" "$WORK"; then
	echo "lsof-host-test: FAIL"
	exit 1
fi
