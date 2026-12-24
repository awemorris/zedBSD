#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Builds the SD slot watcher against fake slots and a fake clock, and runs the
# checks of a card taken out and put in.
#   sh tests/mmc-slot-host-test.sh OUTDIR
set -eu

root=$(cd -- "$(dirname -- "$0")/.." && pwd)
out=$1
mkdir -p "$out"

# The test includes the watcher without its include lines.
sed '/^#include/d' "$root/src/drivers/mmc/mmc-slot.c" > "$out/mmc-slot-under-test.c"

cc -std=gnu99 -O2 -Wall -Wextra -Werror \
	-I"$root/include" -I"$out" \
	"$root/tests/mmc-slot-host-test.c" -o "$out/mmc-slot-host-test"

"$out/mmc-slot-host-test"
