#!/bin/sh
# Builds tests/browser-library-rows-host-test.c with the browser shell's
# library-rows.c and history.c, runs it with ASan and UBSan in the zone of
# Tokyo and of New York, and times 50,000 visits in an -O2 build without them,
# from the top of the tree.
# Last line: browser-library-rows-host-test: PASS or FAIL.
#   sh tests/browser-library-rows-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=browser-library-rows-host-test
out=${1:-build/tmp/browser-library-rows}
mkdir -p "$out"
shell=userland/desktop/browser/shell
sources="tests/browser-library-rows-host-test.c $shell/library-rows.c $shell/history.c"
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Iuserland/desktop/browser $sources -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O2 -Wall -Wextra -Werror -Iuserland/desktop/browser $sources -o "$out/speed" ||
	{ echo "$name: FAIL (build of the timing)"; exit 1; }
failed=0
TZ=Asia/Tokyo ASAN_OPTIONS=detect_leaks=1 timeout 120 "$out/test" tokyo || failed=1
TZ=America/New_York ASAN_OPTIONS=detect_leaks=1 timeout 120 "$out/test" newyork || failed=1
TZ=Asia/Tokyo timeout 120 "$out/speed" speed || failed=1
if [ "$failed" -ne 0 ]; then
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
