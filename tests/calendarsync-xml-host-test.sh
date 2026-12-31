#!/bin/sh
# Builds and runs tests/calendarsync-xml-host-test.c against the reader of a
# WebDAV answer's XML (calendarsync/xml.c), with the address and undefined
# behaviour sanitizers.
#
#   sh tests/calendarsync-xml-host-test.sh [OUTDIR]
#
# The last line is `calendarsync-xml: PASS` or `calendarsync-xml: FAIL (N)`;
# exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/calendarsync-xml}
CC=${CC:-cc}

mkdir -p "$OUT" || exit 2

$CC -std=c11 -D_DEFAULT_SOURCE -g -O1 -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$ROOT" \
	"$ROOT/tests/calendarsync-xml-host-test.c" \
	"$ROOT/userland/desktop/calendarsync/xml.c" \
	-o "$OUT/calendarsync-xml-host-test" || exit 2

exec timeout 300 "$OUT/calendarsync-xml-host-test"
