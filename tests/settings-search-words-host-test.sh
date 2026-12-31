#!/bin/sh
# Builds and runs tests/settings-search-words-host-test.c under ASan and UBSan
# from the top of the tree.
# Last line: settings-search-words-host-test: PASS or FAIL.
#   sh tests/settings-search-words-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=settings-search-words-host-test
out=${1:-build/tmp/settings-search-words}
mkdir -p "$out"

SANITIZE=address,undefined sh tests/settings-host-build.sh "$out" > "$out/build.log" 2>&1 ||
	{ echo "$name: FAIL (build of Settings, see $out/build.log)"; exit 1; }
cc=${CC:-cc}
$cc -O1 -g -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -D_GNU_SOURCE \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$out/include" -Iuserland/desktop/settings -Iuserland/desktop/libkeiland -I. \
    -c tests/settings-search-words-host-test.c -o "$out/test.o" ||
	{ echo "$name: FAIL (build)"; exit 1; }
objects=$(ls "$out"/obj/*.o | grep -v '/host-settings-host-render\.o$')
$cc -fsanitize=address,undefined -Wl,--wrap=kl_header -o "$out/test" "$out/test.o" $objects -lm -pthread ||
	{ echo "$name: FAIL (link)"; exit 1; }
timeout 300 "$out/test"
