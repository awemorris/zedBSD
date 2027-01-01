#!/bin/sh
# Builds and runs tests/libpdf-mask-host-test.c against libpdf's display
# list and CPU rasterizer on the host.
#   sh tests/libpdf-mask-host-test.sh [WORK_DIR]
# Set CC to pick the compiler (default: cc) and SANITIZE=address,undefined to
# run with sanitizers.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
tree="$(pwd -P)"
if [ $# -ge 1 ]; then
	out="$1"
else
	out="$tree/build/tmp/libpdf-mask"
fi
mkdir -p "$out/include" || { echo "libpdf-mask-host-test: FAIL (mkdir)"; exit 1; }
out="$(cd "$out" && pwd -P)"
ln -sfn "$tree/include/libc/pdf.h" "$out/include/pdf.h"

san_flags=""
if [ -n "${SANITIZE:-}" ]; then
	san_flags="-fsanitize=$SANITIZE -fno-sanitize-recover=all"
fi

${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Werror $san_flags \
	-I"$out/include" -Iuserland/desktop/libpdf \
	tests/libpdf-mask-host-test.c \
	userland/desktop/libpdf/display.c \
	userland/desktop/libpdf/raster.c \
	-lm -o "$out/test" || { echo "libpdf-mask-host-test: FAIL (build)"; exit 1; }

"$out/test"
