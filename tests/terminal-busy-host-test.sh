#!/bin/sh
# Builds and runs tests/terminal-busy-host-test.c against a Linux build of
# libkeiland (LINUX_BUILD, the folder with lib/libkeiland.so), with
# a Wayland server of its own (libwayland-server).
#
#   sh tests/terminal-busy-host-test.sh [LINUX_BUILD [OUTDIR]]
#
# LINUX_BUILD defaults to KEILAND_LINUX_BUILD, or to build/keiland-linux.
# The last line is `terminal-busy-host-test: PASS (N checks)` or FAIL; exits 2
# if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
LINUX_BUILD=${1:-${KEILAND_LINUX_BUILD:-$ROOT/build/keiland-linux}}
if [ ! -e "$LINUX_BUILD/lib/libkeiland.so" ]; then
	echo "no lib/libkeiland.so in $LINUX_BUILD (make -f apps/keiland/linux/Makefile builds it)" >&2
	echo "usage: sh tests/terminal-busy-host-test.sh [LINUX_BUILD [OUTDIR]]" >&2
	exit 2
fi
LIB=$(cd "$LINUX_BUILD/lib" && pwd) || exit 2
INC=$(cd "$LINUX_BUILD/include" && pwd) || exit 2
OUT=${2:-$ROOT/build/tmp/terminal-busy-host-test}
mkdir -p "$OUT" || exit 2
OUT=$(cd "$OUT" && pwd) || exit 2

cd "$ROOT" || exit 2
timeout 120 "${CC:-cc}" -std=gnu17 -Wall -Wextra -Werror -O1 -g -Iapps/keiland/include -I"$INC" \
	tests/terminal-busy-host-test.c -o "$OUT/terminal-busy-host-test" -L"$LIB" -lkeiland -lwayland-server -pthread \
	-Wl,-rpath,"$LIB" || exit 2
run=$(mktemp -d "$OUT/run.XXXXXX") || exit 2
chmod 700 "$run"
HOME=$run XDG_RUNTIME_DIR=$run LD_LIBRARY_PATH="$LIB" timeout 30 "$OUT/terminal-busy-host-test"
