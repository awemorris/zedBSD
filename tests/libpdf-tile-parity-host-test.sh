#!/bin/sh
# Builds and runs tests/libpdf-tile-parity-host-test.c against libpdf.so on the
# Linux host.  Verifies 0-diff tile parity across scales 0.5/1/1.5/2/4/8 and
# three tile sizes (64, 128, 256), double-rounding idempotency, and non-integer
# offsets.
#   sh tests/libpdf-tile-parity-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
tree="$(pwd -P)"
build_root="${LIBPDF_BUILD:-$tree/build/browser-linux}"
if [ $# -ge 1 ]; then
	out="$1"
else
	out="$tree/build/tmp/libpdf-tile-parity"
fi
mkdir -p "$out" || { echo "libpdf-tile-parity-host-test: FAIL (mkdir)"; exit 1; }
out="$(cd "$out" && pwd -P)"

san_flags=""
if [ -n "${SANITIZE:-}" ]; then
	san_flags="-fsanitize=$SANITIZE -fno-sanitize-recover=all -shared-libsan"
	san_lib="$(${CC:-clang} -print-file-name=libclang_rt.asan-x86_64.so 2>/dev/null)"
	if [ -n "$san_lib" ] && [ "$san_lib" != "libclang_rt.asan-x86_64.so" ]; then
		san_dir="$(dirname -- "$san_lib")"
		san_flags="$san_flags -Wl,-rpath,$san_dir -Wl,-rpath-link,$san_dir"
	fi
fi

${CC:-clang} -std=gnu11 -O1 -g -Wall -Wextra -Werror $san_flags \
	-I"$build_root/include" \
	tests/libpdf-tile-parity-host-test.c \
	-L"$build_root/lib" -lpdf -lm \
	-Wl,-rpath,"$build_root/lib" -Wl,-rpath-link,"$build_root/lib" \
	-o "$out/test" || { echo "libpdf-tile-parity-host-test: FAIL (build)"; exit 1; }

"$out/test" "$out/sample.pdf"
