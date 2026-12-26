#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Builds the mp1 SD card slot driver, the SD memory card layer and the device
# tree reader against a model of the controller and a card, plain and with the
# address and undefined behavior sanitizers, and runs every scenario of both.
#   sh tests/mp1-mmc-host-test.sh OUTDIR [SOURCE]
# SOURCE is the driver to check, src/drivers/platform/mp1/mp1-mmc.c by default.
set -eu

root=$(cd -- "$(dirname -- "$0")/.." && pwd)
out=$1
source=${2:-$root/src/drivers/platform/mp1/mp1-mmc.c}
mkdir -p "$out"

build() {
	cc -std=gnu99 -O1 -g -Wall -Wextra -Werror $2 \
		-I"$root/include" -I"$root/src" \
		-DDRIVER_SOURCE="\"$source\"" \
		"$root/tests/mp1-mmc-host-test.c" \
		"$root/src/drivers/mmc/sd-card.c" \
		"$root/src/drivers/generic/fdt.c" \
		-o "$1"
}

build "$out/mp1-mmc-host-test" ""
build "$out/mp1-mmc-host-test-san" "-fsanitize=address,undefined -fno-sanitize-recover=all"

status=0
for binary in "$out/mp1-mmc-host-test" "$out/mp1-mmc-host-test-san"; do
	passed=0
	failed=0
	for scenario in $("$binary" list); do
		if timeout 60 "$binary" "$scenario" > "$out/$scenario.log" 2>&1; then
			passed=$((passed + 1))
		else
			failed=$((failed + 1))
			status=1
			echo "== $scenario"
			grep -E '^FAIL|: FAIL|ERROR|runtime error' "$out/$scenario.log" || tail -5 "$out/$scenario.log"
		fi
	done
	echo "$(basename "$binary"): $passed scenarios passed, $failed failed"
done
exit $status
