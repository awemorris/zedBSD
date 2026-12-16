#!/bin/sh
# Builds and runs tests/generic-dma-view-release-host-test.c with
# src/drivers/generic/dma.c unchanged, under ASan and UBSan, from the top of
# the tree.  Last line: PASS or FAIL.
#   sh tests/generic-dma-view-release-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/generic-dma-view-release}
mkdir -p "$out"
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Iinclude -I. \
    ${DMA_C:-src/drivers/generic/dma.c} \
    tests/generic-dma-view-release-host-test.c -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test" || { echo "FAIL"; exit 1; }
