#!/bin/sh
# Builds and runs, under ASan and UBSan from the top of the tree, the host test
# of sessiond's rules for the changes it keeps for the person at the screen:
# tests/sessiond-confirm-rules-host-test.c with
# userland/desktop/sessiond/confirm-rules.c alone.  The compiler is $CC, cc by
# default.  The last line is the test's PASS or FAIL; exits 2 if it cannot
# build.
#   sh tests/sessiond-confirm-rules-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/sessiond-confirm-rules-host}
mkdir -p "$out" || exit 2
out=$(cd "$out" && pwd) || exit 2
TMPDIR=$out
export TMPDIR

${CC:-cc} -std=gnu99 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -I. \
    -o "$out/test" tests/sessiond-confirm-rules-host-test.c userland/desktop/sessiond/confirm-rules.c ||
	{ echo "sessiond-confirm-rules-host-test: FAIL (build)"; exit 2; }
timeout 60 "$out/test"
