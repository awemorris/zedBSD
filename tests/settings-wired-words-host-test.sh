#!/bin/sh
# Builds and runs tests/settings-wired-words-host-test.c against Settings'
# wired.c, libkeiland's translate.c and the tree's catalogs under ASan and
# UBSan, from the top of the tree.  Last line: settings-wired-words-host-test:
# PASS or FAIL.
#   sh tests/settings-wired-words-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
top=$(pwd -P)
name=settings-wired-words-host-test
out=${1:-build/tmp/settings-wired-words}
mkdir -p "$out/include/truetype" || exit 1

# The desktop's public headers, without the rest of the system's.
ln -sfn "$top/include/libc/keiland" "$out/include/keiland"
ln -sfn "$top/include/libc/truetype/truetype.h" "$out/include/truetype/truetype.h"
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$out/include" -Iuserland/desktop/settings -Iuserland/desktop/libkeiland -I. \
    tests/settings-wired-words-host-test.c userland/desktop/settings/wired.c \
    userland/desktop/libkeiland/translate.c -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
timeout 60 "$out/test"
