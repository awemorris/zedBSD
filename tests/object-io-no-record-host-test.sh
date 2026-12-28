#!/bin/sh
# Builds and runs tests/object-io-no-record-host-test.c against the real
# src/kern/vm/object-io.c on the host.
#
#   sh tests/object-io-no-record-host-test.sh [WORKDIR]
#
# OBJECT_IO_TEST_SOURCE names an alternate copy of object-io.c (used for
# mutation checks).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}

mkdir -p "$ROOT/build/tmp" || exit 1
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/object-io-no-record.XXXXXX")}
mkdir -p "$WORK" || exit 1
echo "work directory: $WORK"

resource=$("$CC" -print-resource-dir) || exit 1
source_flag=
if [ -n "${OBJECT_IO_TEST_SOURCE:-}" ]; then
	source_flag="-DOBJECT_IO_TEST_SOURCE=\"$OBJECT_IO_TEST_SOURCE\""
fi

"$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
    -isystem "$resource/include" -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 \
    -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" -I"$ROOT/src/kern/vm" \
    $source_flag -c "$ROOT/tests/object-io-no-record-host-test.c" -o "$WORK/test.o" ||
	{ echo "FAIL (build test.o)"; exit 1; }
"$CC" -no-pie -Wl,--unresolved-symbols=ignore-all "$WORK/test.o" -o "$WORK/test" ||
	{ echo "FAIL (link)"; exit 1; }

if ! timeout 60 "$WORK/test"; then
	echo "FAIL"
	exit 1
fi
echo "PASS"
