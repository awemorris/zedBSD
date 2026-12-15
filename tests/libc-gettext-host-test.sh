#!/bin/sh
# Builds src/libc/locale.c and src/libc/locale-db.c for the host and runs
# tests/libc-gettext-host-test.c against them.
#
#   sh tests/libc-gettext-host-test.sh [LOCALE_C [WORKDIR]]
#
# LOCALE_C can be given (the mutation check does) and defaults to the tree's
# file.  Every public name the two files define is changed to zed_<name> so
# that the host's C library is left alone.  The last line is
# `libc-gettext-host-test: PASS` or `FAIL`; exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
LOCALE_C=${1:-$ROOT/src/libc/locale.c}
WORK=${2:-$ROOT/build/tmp/libc-gettext}
LOCALE_DB_C=$ROOT/src/libc/locale-db.c
mkdir -p "$WORK" || exit 2
CFLAGS="-std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-function -fno-builtin -fno-pie -nostdinc -isystem $ROOT/include/libc -I$ROOT/include -I$ROOT -I$ROOT/src/libc -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64"

cc $CFLAGS -c "$LOCALE_C" -o "$WORK/locale-plain.o" || exit 2
cc $CFLAGS -c "$LOCALE_DB_C" -o "$WORK/locale-db-plain.o" || exit 2
defs=
for name in $(nm --defined-only -g "$WORK/locale-plain.o" "$WORK/locale-db-plain.o" | awk 'NF == 3 { print $3 }' | sort -u); do
	defs="$defs -D$name=zed_$name"
done
cc $CFLAGS $defs -c "$LOCALE_C" -o "$WORK/locale.o" || exit 2
cc $CFLAGS $defs -c "$LOCALE_DB_C" -o "$WORK/locale-db.o" || exit 2
# The test itself uses the host's headers.
cc -std=gnu11 -O1 -g -Wall -Wextra -c "$ROOT/tests/libc-gettext-host-test.c" -o "$WORK/test.o" || exit 2
cc -no-pie "$WORK/test.o" "$WORK/locale.o" "$WORK/locale-db.o" -Wl,--unresolved-symbols=ignore-all -o "$WORK/test" || exit 2
"$WORK/test" "$WORK/catalogs"
