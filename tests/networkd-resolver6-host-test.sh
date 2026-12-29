#!/bin/sh
# Builds and runs tests/networkd-resolver6-host-test.c against
# networkd/resolver6.c and net/resolvconf.c under ASan and UBSan, from the
# top of the tree.  Last line: PASS or FAIL.
#   sh tests/networkd-resolver6-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/networkd-resolver6}
mkdir -p "$out"
${CC:-cc} -std=gnu99 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I. userland/base/networkd/resolver6.c userland/base/net/resolvconf.c \
    tests/networkd-resolver6-host-test.c -o "$out/test" ||
	{ echo "networkd-resolver6-host-test: FAIL (build)"; exit 1; }
timeout 60 "$out/test" >"$out/run.log" 2>&1
status=$?
tail -20 "$out/run.log"
[ "$status" -eq 0 ] || echo "networkd-resolver6-host-test: FAIL (exit $status)"
exit "$status"
