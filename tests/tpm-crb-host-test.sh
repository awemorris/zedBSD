#!/bin/sh
# Builds and runs tests/tpm-crb-host-test.c against
# src/drivers/tpm/tpm-crb.c, under ASan and UBSan, from the top of the tree.
# Last line: PASS or FAIL.
#   sh tests/tpm-crb-host-test.sh [WORKDIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
root=$(pwd)
work=${1:-${TMPDIR:-build/tmp}/tpm-crb}
mkdir -p "$work"
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Iinclude -Isrc \
    -DCRB_SOURCE="\"$root/src/drivers/tpm/tpm-crb.c\"" \
    tests/tpm-crb-host-test.c -o "$work/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$work/test"
