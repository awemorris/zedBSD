#!/bin/sh
# Builds and runs tests/resolvconf-host-test.c against net/dhcp.c and
# net/resolvconf.c under ASan and UBSan, from the top of the tree.
# Last line: PASS or FAIL.
#   sh tests/resolvconf-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/resolvconf-host}
mkdir -p "$out"
${CC:-cc} -std=gnu99 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I. userland/base/net/dhcp.c userland/base/net/resolvconf.c \
    tests/resolvconf-host-test.c -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test" >"$out/run.log" 2>&1
status=$?
tail -20 "$out/run.log"
[ "$status" -eq 0 ] || echo "FAIL (exit $status)"
exit "$status"
