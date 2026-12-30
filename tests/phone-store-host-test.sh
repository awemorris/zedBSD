#!/bin/sh
# Builds and runs tests/phone-store-host-test.c against Phone's store (its
# contacts and messages on the disk) under ASan and UBSan, with its stores
# made under OUTDIR.
#
#   sh tests/phone-store-host-test.sh [OUTDIR]
#
# The last line is `phone-store: PASS` or `phone-store: FAIL (N)`; exits 2 if
# it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/phone-store-host-test}
CC=${CC:-cc}

mkdir -p "$OUT/inc/truetype" "$OUT/inc/keiland" "$OUT/obj" || exit 2
cp "$ROOT/include/libc/truetype/truetype.h" "$OUT/inc/truetype/" || exit 2
cp "$ROOT"/include/libc/keiland/keiland*.h "$OUT/inc/keiland/" || exit 2

cd "$ROOT" || exit 2
STORES=$(mktemp -d "$OUT/stores.XXXXXX") || exit 2
SAN="-fsanitize=address,undefined -fno-sanitize-recover=all"
FLAGS="-std=c11 -D_DEFAULT_SOURCE -g -O1 -Wall -Wextra -Werror -Wdeclaration-after-statement -I$OUT/inc -I. -Iuserland/desktop/phone"

OBJECTS=""
for src in tests/phone-store-host-test.c userland/desktop/phone/store.c userland/desktop/phone/phonebook.c; do
	obj="$OUT/obj/$(basename "$src" .c).o"
	timeout 120 "$CC" $FLAGS $SAN -c "$src" -o "$obj" || exit 2
	OBJECTS="$OBJECTS $obj"
done
timeout 120 "$CC" $SAN -o "$OUT/phone-store-host-test" $OBJECTS || exit 2
timeout 300 "$OUT/phone-store-host-test" "$STORES"
