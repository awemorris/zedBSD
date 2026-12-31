#!/bin/sh
# Builds and runs tests/procfile-host-test.c with userland/base/common/procfile.c.
#
#   sh tests/procfile-host-test.sh [WORKDIR]
#
# Last line: procfile-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-cc}

mkdir -p "$ROOT/build/tmp" || exit 1
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/procfile-host-test.XXXXXX")}
mkdir -p "$WORK" || exit 1

flags="-std=c99 -O1 -g -Wall -Wextra -Werror -I$ROOT -I$ROOT/include"

"$CC" $flags \
	"$ROOT/userland/base/common/procfile.c" \
	"$ROOT/tests/procfile-host-test.c" \
	-o "$WORK/test" || {
	echo "procfile-host-test: FAIL (build)"
	exit 1
}

if ! "$WORK/test"; then
	echo "procfile-host-test: FAIL"
	exit 1
fi
