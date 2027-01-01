#!/bin/sh
# Builds and runs tests/tmpfs-store-reserve-host-test.c against the real
# src/kern/tmpfs/tmpfs-pages.c and tmpfs.c on the host.
#
#   sh tests/tmpfs-store-reserve-host-test.sh [WORKDIR]
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}

mkdir -p "$ROOT/build/tmp" || exit 1
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/tmpfs-store-reserve.XXXXXX")}
mkdir -p "$WORK" || exit 1
echo "work directory: $WORK"

resource=$("$CC" -print-resource-dir) || exit 1
"$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
    -isystem "$resource/include" -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 \
    -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" -I"$ROOT/src/kern/tmpfs" \
    -c "$ROOT/tests/tmpfs-store-reserve-host-test.c" -o "$WORK/test.o" ||
	{ echo "FAIL (build test.o)"; exit 1; }
"$CC" -no-pie -Wl,--unresolved-symbols=ignore-all "$WORK/test.o" -o "$WORK/test" ||
	{ echo "FAIL (link)"; exit 1; }

if ! timeout 60 "$WORK/test"; then
	echo "FAIL"
	exit 1
fi
