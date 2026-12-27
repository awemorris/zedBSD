#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Builds the mp1 Ethernet driver and the device tree reader against a model of
# the MAC, its DMA memory and the kernel calls, with the address and undefined
# behavior sanitizers, and runs every scenario (tests/mp1-ethernet-host-test.c).
# It needs clang (or CC).
#   sh tests/mp1-ethernet-host-test.sh OUTDIR [SOURCE]
# SOURCE is the driver to check, src/drivers/platform/mp1/mp1-ethernet.c by
# default.
set -eu

root=$(cd -- "$(dirname -- "$0")/.." && pwd)
out=$1
source=${2:-$root/src/drivers/platform/mp1/mp1-ethernet.c}
cc=${CC:-clang}
mkdir -p "$out"

# The sources are built as the kernel builds them, against zedBSD's own
# headers, and linked with the host's C library.
flags="-std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all"
flags="$flags -ffreestanding -nostdinc -isystem $("$cc" -print-resource-dir)/include"
flags="$flags -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64"
"$cc" $flags -I"$root/include" -I"$root/include/libc" -I"$root/src" \
	-DDRIVER_SOURCE="\"$source\"" \
	"$root/tests/mp1-ethernet-host-test.c" \
	"$root/src/drivers/generic/fdt.c" \
	-o "$out/mp1-ethernet-host-test"

binary=$out/mp1-ethernet-host-test
status=0
passed=0
failed=0
for scenario in $("$binary" list); do
	if timeout 120 "$binary" "$scenario" > "$out/$scenario.log" 2>&1; then
		passed=$((passed + 1))
	else
		failed=$((failed + 1))
		status=1
		echo "== $scenario"
		grep -E '^FAIL|: FAIL|ERROR|runtime error' "$out/$scenario.log" | head -20 || tail -5 "$out/$scenario.log"
	fi
done
echo "mp1-ethernet-host-test: $passed scenarios passed, $failed failed"
exit $status
