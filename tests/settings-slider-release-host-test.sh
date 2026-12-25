#!/bin/sh
# Builds and runs tests/settings-slider-release-host-test.c (Settings'
# widgets.c and libkeiland's ui.c and widgets.c, unchanged) under ASan and
# UBSan, from the top of the tree.  Last line: PASS or FAIL.
#   sh tests/settings-slider-release-host-test.sh [BUILD_DIR]
# SE_WIDGETS_C and KL_WIDGETS_C name other copies of the two widgets.c (the
# mutation check uses them).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/settings-slider-release}
mkdir -p "$out"
d=userland/desktop
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I. -Iapps/keiland/include -I$d/libkeiland/ui -I$d/include -I$d -I$d/settings \
    ${SE_WIDGETS_C:-$d/settings/widgets.c} \
    ${KL_WIDGETS_C:-$d/libkeiland/ui/widgets.c} \
    $d/libkeiland/ui/ui.c \
    tests/settings-slider-release-host-stubs.c \
    tests/settings-slider-release-host-test.c -lm -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test"
