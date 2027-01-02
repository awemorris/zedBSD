#!/bin/sh
# Builds and runs tests/libpdf-calculator-host-test.c against libpdf's
# PostScript calculator functions on the host.
#   sh tests/libpdf-calculator-host-test.sh [WORK_DIR]
# Set CC to pick the compiler (default: cc) and SANITIZE=address,undefined to
# run with sanitizers.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
tree="$(pwd -P)"
if [ $# -ge 1 ]; then
	out="$1"
else
	out="$tree/build/tmp/libpdf-calculator"
fi
mkdir -p "$out/include" || { echo "libpdf-calculator-host-test: FAIL (mkdir)"; exit 1; }
out="$(cd "$out" && pwd -P)"
ln -sfn "$tree/include/libc/pdf.h" "$out/include/pdf.h"

san_flags=""
if [ -n "${SANITIZE:-}" ]; then
	san_flags="-fsanitize=$SANITIZE -fno-sanitize-recover=all"
fi

${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Werror $san_flags \
	-I"$out/include" -Iuserland/desktop/libpdf \
	tests/libpdf-calculator-host-test.c \
	userland/desktop/libpdf/calculator.c \
	userland/desktop/libpdf/object.c \
	-lm -o "$out/test" || { echo "libpdf-calculator-host-test: FAIL (build)"; exit 1; }

"$out/test"
