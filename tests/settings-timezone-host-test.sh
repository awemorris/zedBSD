#!/bin/sh
# Builds and runs tests/settings-timezone-host-test.c (Settings' timezone.c
# and page-date-time.c unchanged) under ASan and UBSan, from the top of the
# tree.  Last line: PASS or FAIL.
#   sh tests/settings-timezone-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
top="$(pwd -P)"
out=${1:-build/tmp/settings-timezone}
mkdir -p "$out/include/keiland" "$out/include/truetype"
for h in "$top/include/libc/keiland/"keiland*.h; do
	ln -sfn "$h" "$out/include/keiland/$(basename "$h")"
done
ln -sfn "$top/include/libc/truetype/truetype.h" "$out/include/truetype/truetype.h"
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -Wno-format-truncation -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$out/include" -Iuserland/desktop/settings -I. \
    ${ZONE_C:-userland/desktop/settings/timezone.c} \
    ${DATE_TIME_C:-userland/desktop/settings/page-date-time.c} \
    tests/settings-timezone-host-test.c -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test"
