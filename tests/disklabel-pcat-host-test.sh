#!/bin/sh
# Host test of the choice between GPT and legacy MBR (src/drivers/disklabel).
#
#   sh tests/disklabel-pcat-host-test.sh [WORKDIR]
#   PCAT_C=/path/to/pcat.c sh tests/disklabel-pcat-host-test.sh [WORKDIR]
#
# Builds tests/disklabel-pcat-host-test.c with the real pcat.c, gpt.c and
# mbr.c and runs its cases.  PCAT_C names another pcat.c to build instead.
# The last line is "disklabel-pcat: PASS" or "disklabel-pcat: FAIL (n)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-${TMPDIR:-$ROOT/build/tmp}/disklabel-pcat}
PCAT=${PCAT_C:-$ROOT/src/drivers/disklabel/pcat.c}
mkdir -p "$WORK"

if ! cc -std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    -fno-sanitize-recover=all -I"$ROOT/include" \
    "$ROOT/tests/disklabel-pcat-host-test.c" "$PCAT" \
    "$ROOT/src/drivers/disklabel/gpt.c" "$ROOT/src/drivers/disklabel/mbr.c" \
    -o "$WORK/test"; then
	echo "disklabel-pcat: FAIL (did not build)"
	exit 1
fi

exec timeout 60 "$WORK/test"
