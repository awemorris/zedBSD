#!/bin/sh
# Builds and runs tests/libpdf-type1-leniv-host-test.c against libpdf's Type 1
# reader on the host.  Tests synthetic Type 1 fonts with lenIV = 4, 0, and -1.
#   sh tests/libpdf-type1-leniv-host-test.sh [WORK_DIR]
# Set CC to pick the compiler (default: cc) and SANITIZE=address,undefined to
# run with sanitizers.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
tree="$(pwd -P)"
if [ $# -ge 1 ]; then
	out="$1"
else
	out="$tree/build/tmp/libpdf-type1-leniv"
fi
mkdir -p "$out/include" || { echo "libpdf-type1-leniv-host-test: FAIL (mkdir)"; exit 1; }
out="$(cd "$out" && pwd -P)"
ln -sfn "$tree/include/libc/pdf.h" "$out/include/pdf.h"

san_flags=""
if [ -n "${SANITIZE:-}" ]; then
	san_flags="-fsanitize=$SANITIZE -fno-sanitize-recover=all"
fi

${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Werror $san_flags \
	-I"$out/include" -Iuserland/desktop/libpdf \
	tests/libpdf-type1-leniv-host-test.c \
	userland/desktop/libpdf/type1.c \
	userland/desktop/libpdf/charstrings.c \
	userland/desktop/libpdf/cff.c \
	userland/desktop/libpdf/cffdata.c \
	-lm -o "$out/test" || { echo "libpdf-type1-leniv-host-test: FAIL (build)"; exit 1; }

"$out/test"
