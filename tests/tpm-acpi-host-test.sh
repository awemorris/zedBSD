#!/bin/sh
# Builds and runs tests/tpm-acpi-host-test.c against
# src/drivers/tpm/tpm-acpi.c, under ASan and UBSan, from the top of the tree.
# Last line: PASS or FAIL.
#   sh tests/tpm-acpi-host-test.sh [WORKDIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
root=$(pwd)
work=${1:-${TMPDIR:-build/tmp}/tpm-acpi}
mkdir -p "$work"
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Iinclude -Isrc \
    -DACPI_SOURCE="\"$root/src/drivers/tpm/tpm-acpi.c\"" \
    tests/tpm-acpi-host-test.c -o "$work/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$work/test"
