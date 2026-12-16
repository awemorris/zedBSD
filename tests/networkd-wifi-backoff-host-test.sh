#!/bin/sh
# Builds and runs tests/networkd-wifi-backoff-host-test.c against networkd's
# wifi-backoff.c under ASan and UBSan, from the top of the tree.  Last line:
# PASS or FAIL.
#   sh tests/networkd-wifi-backoff-host-test.sh [BUILD_DIR]
# BACKOFF_C names another copy of the source (the mutation check).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/networkd-wifi-backoff}
mkdir -p "$out"
${CC:-cc} -std=gnu99 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I. ${BACKOFF_C:-userland/base/networkd/wifi-backoff.c} \
    tests/networkd-wifi-backoff-host-test.c -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test" >"$out/run.log" 2>&1
status=$?
tail -20 "$out/run.log"
[ "$status" -eq 0 ] || echo "FAIL (exit $status)"
exit "$status"
