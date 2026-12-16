#!/bin/sh
# Builds and runs tests/tls-range-host-test.c for both TLS value layouts.
#
#   sh tests/tls-range-host-test.sh [ROOT [BUILD_DIR]]
#
# ROOT is the tree whose include/kern/tls-range.h is tested (default: this
# one); the mutation script points it at a mutated copy.  The last line is
# PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
HERE=$(cd "$(dirname -- "$0")/.." && pwd)
ROOT=${1:-$HERE}
OUT=${2:-$HERE/build/tmp/tls-range}
mkdir -p "$OUT"
rc=0
for variant in plain aarch64; do
	flags=
	[ "$variant" = aarch64 ] && flags=-D__aarch64__
	${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Werror $flags \
	    -I"$ROOT/include" "$HERE/tests/tls-range-host-test.c" \
	    -o "$OUT/test-$variant" || { echo "FAIL (build $variant)"; exit 1; }
	timeout 60 "$OUT/test-$variant" || rc=1
done
if [ $rc -eq 0 ]; then echo PASS; else echo FAIL; fi
exit $rc
