#!/bin/sh
# Builds and runs tests/dispsink-canvas-host-test.c against
# userland/desktop/dispsink/main.c under ASan and UBSan, with everything
# main.c calls stubbed in the test.
#
#   sh tests/dispsink-canvas-host-test.sh [OUTDIR]
#
# The last line is `dispsink-canvas-host-test: PASS` or `FAIL (...)`; exits 2
# if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

root=$(cd "$(dirname -- "$0")/.." && pwd)
out=${1:-$root/build/tmp/dispsink-canvas-host-test}

mkdir -p "$out/include" || exit 2
for name in crypto keiland; do
	ln -sfn "$root/include/libc/$name" "$out/include/$name" || exit 2
done

timeout 120 "${HOST_CC:-cc}" -std=c11 -O1 -g -Wall -Wextra -Werror \
	-D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE \
	-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
	-Wl,--wrap=realloc -I"$out/include" -I"$root" \
	"$root/tests/dispsink-canvas-host-test.c" \
	-o "$out/dispsink-canvas-host-test" -lm || exit 2

timeout 60 "$out/dispsink-canvas-host-test"
status=$?
[ "$status" -eq 0 ] || echo "dispsink-canvas-host-test: FAIL (exit $status)"
exit "$status"
