#!/bin/sh
# Builds and runs tests/uart-output-lock-host-test.c and checks that the
# polled UART drivers use the helper, from the top of the tree.  Last line:
# PASS or FAIL.
#   sh tests/uart-output-lock-host-test.sh [WORKDIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
work=${1:-${TMPDIR:-build/tmp}/uart-output-lock}
mkdir -p "$work"
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Werror \
    -Iinclude -fsanitize=address,undefined -fno-sanitize-recover=all \
    tests/uart-output-lock-host-test.c -o "$work/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$work/test" || exit 1

# Every driver takes and gives the line through the helper, and no loop of its own is left.
bad=0
for f in src/drivers/serial/ns16550.c src/drivers/serial/pl011.c \
    src/drivers/serial/cdns-uart.c src/drivers/platform/rpi-common/rpi-console.c; do
	grep -q 'uart_output_lock_take(&' "$f" || { echo "FAIL: $f does not take the line through the helper"; bad=1; }
	grep -q 'uart_output_lock_give(&' "$f" || { echo "FAIL: $f does not give the line through the helper"; bad=1; }
	if grep -q '__atomic_exchange_n(&[a-z_]*\.*[a-z_>-]*output_lock' "$f"; then
		echo "FAIL: $f still has a loop of its own"; bad=1
	fi
	if grep -q 'LOCK_SPIN_LIMIT' "$f"; then
		echo "FAIL: $f still has a limit of its own"; bad=1
	fi
done
[ "$bad" -eq 0 ] || { echo FAIL; exit 1; }
echo "static checks: ok"
echo PASS
