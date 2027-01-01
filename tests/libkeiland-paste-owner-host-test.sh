#!/bin/sh
# Builds and runs tests/libkeiland-paste-owner-host-test.c (a paste whose
# owner dies part of the way through, in libkeiland's clipboard.c) under
# AddressSanitizer and UndefinedBehaviorSanitizer, from the top of the tree.
# Last line: libkeiland-paste-owner: PASS or FAIL.
#
#   sh tests/libkeiland-paste-owner-host-test.sh [OUTDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
work=${1:-build/tmp/libkeiland-paste-owner}
inc=$work/inc
mkdir -p "$inc/truetype" "$inc/keiland"
cp include/libc/truetype/truetype.h "$inc/truetype/"
cp include/libc/keiland/keiland*.h "$inc/keiland/"
ln -sfn "$PWD/include/libc/wayland" "$inc/wayland"
ln -sfn "$PWD/include/libc/vulkan" "$inc/vulkan"
for n in crypto ssl png zlib webp jpeglib.h gif_lib.h; do ln -sfn "$PWD/include/libc/$n" "$inc/$n"; done
L=userland/desktop/libkeiland
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -Wno-unused-function \
	-ffunction-sections -fdata-sections -Wl,--gc-sections \
	-fsanitize=address,undefined -fno-sanitize-recover=all -pthread \
	-I"$inc" -I"$inc/wayland" -I$L/ui -I. \
	tests/libkeiland-paste-owner-host-test.c -o "$work/test" ||
	{ echo "libkeiland-paste-owner: FAIL (build)"; exit 1; }
timeout 60 "$work/test" || { echo "libkeiland-paste-owner: FAIL"; exit 1; }
echo "libkeiland-paste-owner: PASS"
