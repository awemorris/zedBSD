#!/bin/sh
# Builds userland/base/efiboot/main.c with the host's compiler, over a fake
# firmware and a disk in memory, and checks what `efiboot create` does to
# BootOrder with and without -p, and what is told when the kernel does not
# reach the firmware's variables.  The host's firmware is not touched.
#
#   sh tests/efiboot-order-host-test.sh [MAIN_C [WORKDIR]]
#
# MAIN_C defaults to the tree's file and WORKDIR to build/tmp/efiboot-order.
# The expected orders are derived by hand from the description of create in
# efiboot.8.  The last line is `efiboot-order-host-test: PASS` or `FAIL`;
# exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
MAIN_C=${1:-$ROOT/userland/base/efiboot/main.c}
WORK=${2:-$ROOT/build/tmp/efiboot-order}
mkdir -p "$WORK" || exit 2
WORK=$(cd "$WORK" && pwd) || exit 2
MAIN_C=$(cd "$(dirname -- "$MAIN_C")" && pwd)/$(basename -- "$MAIN_C") || exit 2

# The host has no <sys/sysctl.h>; the one call of it is the test's.
mkdir -p "$WORK/shim/sys" || exit 2
printf '#include <stddef.h>\nint sysctlbyname(const char *, void *, size_t *, const void *, size_t);\n' > "$WORK/shim/sys/sysctl.h" || exit 2

${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Wno-format-truncation \
	-I"$WORK/shim" -I"$ROOT/include" -I"$ROOT" -I"$ROOT/userland/base/efiboot" \
	-DEFIBOOT_MAIN_C="\"$MAIN_C\"" \
	"$ROOT/tests/efiboot-order-host-test.c" "$ROOT/userland/base/diskpart/table.c" \
	-o "$WORK/efiboot-order" || exit 2
timeout 60 "$WORK/efiboot-order"
