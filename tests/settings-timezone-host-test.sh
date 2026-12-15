#!/bin/sh
# Builds and runs tests/settings-timezone-host-test.c (Settings' timezone.c
# unchanged) under ASan and UBSan, from the top of the tree.  Last line: PASS
# or FAIL.
#   sh tests/settings-timezone-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/settings-timezone}
dir=build/tmp/settings-timezone-test
mkdir -p "$out" "$dir"
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -DTEST_DIRECTORY="\"$dir\"" -DSE_TIMEZONE_FILE="\"$dir/timezone\"" \
    ${ZONE_C:-userland/desktop/settings/timezone.c} \
    tests/settings-timezone-host-test.c -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test"
