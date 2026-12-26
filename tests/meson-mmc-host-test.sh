#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Builds the Amlogic SD/eMMC driver and its glue against a fake controller
# and card, and runs the checks that need no device tree.
#   sh tests/meson-mmc-host-test.sh OUTDIR
set -eu

root=$(cd -- "$(dirname -- "$0")/.." && pwd)
out=$1
mkdir -p "$out"

cc -std=gnu99 -O2 -Wall -Wextra -Werror \
	-I"$root/include" -I"$root/src" \
	"$root/src/drivers/generic/fdt.c" \
	"$root/src/drivers/platform/s905x5m/s905x5m-soc.c" \
	"$root/src/drivers/platform/s905x5m/s905x5m-mmc.c" \
	"$root/src/drivers/mmc/meson-mmc.c" \
	"$root/tests/meson-mmc-host-test.c" -o "$out/meson-mmc-host-test"

"$out/meson-mmc-host-test" driver
"$out/meson-mmc-host-test" version1
"$out/meson-mmc-host-test" reported
