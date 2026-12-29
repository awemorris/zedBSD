#!/bin/sh
# Builds and runs tests/networkd-wifi-state-host-test.c against networkd's
# wifi-state.c under ASan and UBSan, from the top of the tree.
#
#   sh tests/networkd-wifi-state-host-test.sh [BUILD_DIR]
#
# Nothing is removed: temporary files stay under BUILD_DIR (default build/tmp).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/networkd-wifi-state}
mkdir -p "$out/work"
${CC:-cc} -std=gnu99 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I. userland/base/networkd/wifi-state.c \
    tests/networkd-wifi-state-host-test.c -o "$out/test" ||
	{ echo "networkd-wifi-state-host-test: FAIL (build)"; exit 1; }
timeout 60 "$out/test" "$out/work" >"$out/run.log" 2>&1
status=$?
tail -20 "$out/run.log"
[ "$status" -eq 0 ] || echo "networkd-wifi-state-host-test: FAIL (exit $status)"
exit "$status"
