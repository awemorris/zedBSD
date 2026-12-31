#!/bin/sh
# Checks WebAssembly's floating-point operations and conversions of
# userland/desktop/libbrowser/vm/raw-float.h, which the header alone holds, on
# chosen values and on a million random ones each.
# Last line: browser-wasm-raw-float-host-test: PASS or FAIL.
#   sh tests/browser-wasm-raw-float-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-${TMPDIR:-build/tmp}/browser-wasm-raw-float}
name=browser-wasm-raw-float-host-test
mkdir -p "$out" || { echo "$name: FAIL (mkdir)"; exit 1; }
${CC:-cc} -std=gnu17 -O2 -g -fwrapv -Wall -Wextra -Werror -I. -Iuserland/desktop/libbrowser \
    tests/browser-wasm-raw-float-host-test.c -o "$out/test" -lm ||
	{ echo "$name: FAIL (build)"; exit 1; }
timeout 600 "$out/test" || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
