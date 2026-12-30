#!/bin/sh
# Builds and runs tests/tpm2-host-test.c against src/drivers/tpm/tpm2.c under
# ASan and UBSan, from the top of the tree.  Last line: PASS or FAIL.
#   sh tests/tpm2-host-test.sh [WORKDIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
work=${1:-${TMPDIR:-build/tmp}/tpm2}
mkdir -p "$work"
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Iinclude -Isrc \
    -DTPM2_SOURCE="\"$root/src/drivers/tpm/tpm2.c\"" \
    tests/tpm2-host-test.c -o "$work/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$work/test"
