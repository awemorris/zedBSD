#!/bin/sh
# Builds src/drivers/acpi/acpi-dev.c and acpi-text.c with
# tests/acpi-table-host-test.c and runs the test under AddressSanitizer
# with UndefinedBehaviorSanitizer.
#
#   sh tests/acpi-table-host-test.sh OUTDIR
#
# Nothing is removed.  The last line is "acpi-table-host-test: PASS" when
# every check passed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
if [ $# -ne 1 ]; then
	echo "usage: $0 OUTDIR" >&2
	exit 2
fi
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=$1
CC=${CC:-cc}
mkdir -p "$OUT"
OUT=$(cd "$OUT" && pwd)
export TMPDIR="$OUT"

$CC -std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$ROOT/include" -I"$ROOT/src" "$ROOT/tests/acpi-table-host-test.c" -o "$OUT/acpi-table-host-test"
timeout 300 "$OUT/acpi-table-host-test"
