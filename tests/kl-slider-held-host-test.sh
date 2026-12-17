#!/bin/sh
# Builds and runs tests/kl-slider-held-host-test.c (libkeiland's widgets.c
# unchanged) under ASan and UBSan, from the top of the tree.  Last line:
# PASS or FAIL.
#   sh tests/kl-slider-held-host-test.sh [BUILD_DIR]
# KL_WIDGETS_C names another copy of widgets.c (the mutation check uses it).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/kl-slider-held}
mkdir -p "$out"
d=userland/desktop
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I$d/libkeiland/ui -I$d/include -I$d \
    ${KL_WIDGETS_C:-$d/libkeiland/ui/widgets.c} \
    tests/kl-slider-held-host-test.c -lm -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test"
