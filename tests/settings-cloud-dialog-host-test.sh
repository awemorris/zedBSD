#!/bin/sh
# Builds and runs tests/settings-cloud-dialog-host-test.c (Settings' Cloud
# page popup on the fake online accounts of tests/settings-host-stubs.c)
# under ASan and UBSan, from the top of the tree.  Last line: PASS or FAIL.
#   sh tests/settings-cloud-dialog-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/settings-cloud-dialog}
mkdir -p "$out"

# Every object of the host renderer, the renderer's own main left out.
SANITIZE=address,undefined sh tests/settings-host-build.sh "$out" > "$out/build.log" 2>&1 ||
	{ echo "FAIL (build of Settings)"; exit 1; }
cc=${CC:-cc}
$cc -O1 -g -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -D_GNU_SOURCE \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$out/include" -Iuserland/desktop/settings -Iuserland/desktop/libkeiland -I. \
    -c tests/settings-cloud-dialog-host-test.c -o "$out/test.o" ||
	{ echo "FAIL (build)"; exit 1; }
objects=$(ls "$out"/obj/*.o | grep -v '/host-settings-host-render\.o$')
$cc -fsanitize=address,undefined -o "$out/test" "$out/test.o" $objects -lm -pthread ||
	{ echo "FAIL (link)"; exit 1; }
timeout 300 "$out/test"
