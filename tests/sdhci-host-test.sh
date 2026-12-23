#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Builds the SDHCI driver against a fake controller and card, and runs the
# checks of its commands, its recovery and a card taken out of the slot.
#   sh tests/sdhci-host-test.sh OUTDIR
set -eu

root=$(cd -- "$(dirname -- "$0")/.." && pwd)
out=$1
mkdir -p "$out"

# The test includes the driver without its include lines.
sed '/^#include/d' "$root/src/drivers/mmc/sdhci.c" > "$out/sdhci-under-test.c"

cc -std=gnu99 -O2 -Wall -Wextra -Werror \
	-I"$root/include" -I"$out" \
	"$root/tests/sdhci-host-test.c" -o "$out/sdhci-host-test"

"$out/sdhci-host-test"
