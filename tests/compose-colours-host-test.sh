#!/bin/sh
# Builds tests/compose-colours-host-test.c (artwork/compose.h) under
# AddressSanitizer and UndefinedBehaviorSanitizer and runs it, from the top of
# the tree.  Last line: compose-colours: PASS or FAIL.
#   sh tests/compose-colours-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
out=${1:-build/tmp/compose-colours}
mkdir -p "$out"
${CC:-cc} -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I. tests/compose-colours-host-test.c -lm -o "$out/test" ||
	{ echo "compose-colours: FAIL (build)"; exit 1; }
timeout 60 "$out/test"
