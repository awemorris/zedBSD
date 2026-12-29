#!/bin/sh
# Builds and runs tests/keiland-panes-keep-host-test.c against panes.c,
# panes-keep.c, libkeiland's settings-cache.c and settings-app.c, and
# settings-keys.c under ASan and UBSan on a temporary HOME under OUTDIR.
#
#   sh tests/keiland-panes-keep-host-test.sh [OUTDIR]
#
# The last line is `keiland-panes-keep-host-test: PASS` or `FAIL (N)`; exits 2
# if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/keiland-panes-keep-host-test}
CC=${CC:-cc}

mkdir -p "$OUT/inc/keiland" "$OUT/obj" || exit 2
cp "$ROOT"/include/libc/keiland/keiland*.h "$OUT/inc/keiland/" || exit 2

cd "$ROOT" || exit 2
U=userland/desktop
L=$U/libkeiland
SAN="-fsanitize=address,undefined -fno-sanitize-recover=all"

compile() {
	prefix=$1
	flags=$2
	shift 2
	for src in "$@"; do
		obj="$OUT/obj/$prefix-$(basename "$src" .c).o"
		timeout 120 "$CC" $flags $SAN -c "$src" -o "$obj" || exit 2
		OBJECTS="$OBJECTS $obj"
	done
}

OBJECTS=""
STRICT="-std=c11 -D_DEFAULT_SOURCE -g -O1 -Wall -Wextra -Werror -Wdeclaration-after-statement -I$OUT/inc -I."
KEEP_FLAGS="-std=c11 -D_DEFAULT_SOURCE -g -O1 -Wall -Wextra -Werror -Wdeclaration-after-statement -I$OUT/inc -I. -I$L"
LIB_FLAGS="-std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -I$OUT/inc -I. -I$L"

compile pn "$STRICT" "$U/panes/panes.c" "$U/panes/panes-keep.c"
compile test "$KEEP_FLAGS" tests/keiland-panes-keep-host-test.c
compile kl "$LIB_FLAGS" \
	"$L/settings-cache.c" "$L/settings-app.c" \
	"$U/settings-keys/settings-keys.c"

timeout 120 "$CC" $SAN -o "$OUT/keiland-panes-keep-host-test" $OBJECTS -lm || exit 2

home_dir=$(mktemp -d "$OUT/home.XXXXXX") || exit 2
exec timeout 300 "$OUT/keiland-panes-keep-host-test" "$home_dir"
