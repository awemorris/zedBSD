#!/bin/sh
# Builds and runs tests/cadence-gem-host-test.c: the Cadence GEM driver's
# shapes, then the Raspberry Pi 5's glue against its recorded trace.
#
#   sh tests/cadence-gem-host-test.sh [WORKDIR]
#
# Nothing is removed: everything goes in WORKDIR (default a new directory
# below build/tmp).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
repo=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$repo/build/tmp"
out=${1:-$(mktemp -d "$repo/build/tmp/cadence-gem.XXXXXX")}
mkdir -p "$out"
export TMPDIR="$repo/build/tmp"
CC=${CC:-cc}
# Each driver is compiled as a copy without its include lines, behind the test's header.
copies=
for file in ethernet/cadence-gem.c ethernet/bcm54213pe.c ethernet/mii-phy.c platform/rpi5/rp1-ethernet.c; do
	copy=$out/$(basename "$file")
	sed '/^#include/d' "$repo/src/drivers/$file" > "$copy"
	copies="$copies $copy"
done
timeout 300 $CC -std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
	-I"$repo/include" -I"$repo/src" -I"$repo/tests" \
	-include "$repo/tests/cadence-gem-host-test.h" \
	-o "$out/cadence-gem" $copies "$repo/tests/cadence-gem-host-test.c"
timeout 60 "$out/cadence-gem"
timeout 60 "$out/cadence-gem" -t > "$out/rp1.trace"
diff "$repo/tests/cadence-gem-rp1.trace" "$out/rp1.trace"
echo "cadence-gem-rp1.trace: same"
