#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Builds the SD memory card layer against a fake controller and card, plain
# and with the address and undefined behavior sanitizers, and runs every
# scenario of both.
#   sh tests/sd-card-host-test.sh OUTDIR [SOURCE]
# SOURCE is the card layer to check, src/drivers/mmc/sd-card.c by default.
set -eu

root=$(cd -- "$(dirname -- "$0")/.." && pwd)
out=$1
source=${2:-$root/src/drivers/mmc/sd-card.c}
mkdir -p "$out"

build() {
	cc -std=gnu99 -O1 -g -Wall -Wextra -Werror $2 \
		-I"$root/include" -I"$root/src" \
		"$source" "$root/tests/sd-card-host-test.c" -o "$1"
}

build "$out/sd-card-host-test" ""
build "$out/sd-card-host-test-san" "-fsanitize=address,undefined -fno-sanitize-recover=all"

status=0
for binary in "$out/sd-card-host-test" "$out/sd-card-host-test-san"; do
	passed=0
	failed=0
	for scenario in $("$binary" list); do
		if "$binary" "$scenario" > "$out/$scenario.log" 2>&1; then
			passed=$((passed + 1))
		else
			failed=$((failed + 1))
			status=1
			grep -E '^FAIL|: FAIL|ERROR|runtime error' "$out/$scenario.log" || cat "$out/$scenario.log"
		fi
	done
	echo "$(basename "$binary"): $passed scenarios passed, $failed failed"
done
exit $status
