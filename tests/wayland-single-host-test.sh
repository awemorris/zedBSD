#!/bin/sh
# Builds and runs the host check of one window at a time, always docked
# (--single; userland/desktop/wayland/shell.c and layout.c).
# Last line: wayland-single: PASS.
#
#   sh tests/wayland-single-host-test.sh OUTDIR
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
root=$(cd "$(dirname -- "$0")/.." && pwd)
out=${1:?usage: wayland-single-host-test.sh OUTDIR}
mkdir -p "$out"
out=$(cd "$out" && pwd)
cd "$root"

# The parts the check does not reach are dropped, or left without a body.
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-I. -Iuserland/desktop/wayland -Iapps/keiland/include \
	-no-pie -ffunction-sections -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all \
	tests/wayland-single-host-test.c userland/desktop/wayland/layout.c -lm -o "$out/single"
timeout 60 "$out/single" > "$out/single.log" || { grep -E 'FAIL|^wayland-single' "$out/single.log" || tail -20 "$out/single.log"; exit 1; }
grep '^wayland-single' "$out/single.log"
