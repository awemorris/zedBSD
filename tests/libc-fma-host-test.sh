#!/bin/sh
# Builds fma and fmaf of src/libc for the host and runs tests/libc-fma-host-test.c.
#
#   sh tests/libc-fma-host-test.sh
#
# The library's files are compiled with the headers of zedBSD, and the names
# they share with the host's C library are changed to zed_<name>.  The test is
# built and run with gcc and with clang, plain and under the sanitizers.
#
# Environment:
#   WORK=DIR     where the objects go (build/tmp/libc-fma)
#   SOURCE=FILE  another fma.c to test (for changed copies)
#
# The last line is `libc-fma-host-test: PASS` or `FAIL` (exit 1); exits 2 if it
# cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${WORK:-$ROOT/build/tmp/libc-fma}
SOURCE=${SOURCE:-$ROOT/src/libc/math/fma.c}
mkdir -p "$WORK" || exit 2
export TMPDIR="$WORK"

LIBRARY_FLAGS="-std=gnu11 -g -Wall -Wextra -Werror -ffreestanding -fno-builtin -nostdinc -isystem $ROOT/include/libc -I$ROOT -I$ROOT/include -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64"
RENAMES="-Dfma=zed_fma -Dfmaf=zed_fmaf -Dferaiseexcept=zed_feraiseexcept -Dfegetround=zed_fegetround -D__libc_errno_location=zed_errno_location"
TEST_FLAGS="-std=gnu11 -g -Wall -Wextra -Werror -fno-builtin -frounding-math -I$ROOT"
SANITIZE="-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"

failed=0
for compiler in gcc clang; do
	for extra in "-O2" "-O1 $SANITIZE"; do
		$compiler $LIBRARY_FLAGS $RENAMES $extra -c "$SOURCE" -o "$WORK/fma.o" || exit 2
		$compiler $LIBRARY_FLAGS $RENAMES $extra -c "$ROOT/src/libc/math/support.c" -o "$WORK/support.o" || exit 2
		$compiler $LIBRARY_FLAGS $RENAMES $extra -c "$ROOT/tests/libc-longdouble/stub.c" -o "$WORK/stub.o" || exit 2
		$compiler $TEST_FLAGS $extra "$ROOT/tests/libc-fma-host-test.c" "$WORK/fma.o" "$WORK/support.o" "$WORK/stub.o" -lm -o "$WORK/test" || exit 2
		echo "$compiler $extra"
		"$WORK/test" || failed=1
	done
done

if [ "$failed" != 0 ]; then
	echo "libc-fma-host-test: FAIL"
	exit 1
fi
echo "libc-fma-host-test: PASS"
