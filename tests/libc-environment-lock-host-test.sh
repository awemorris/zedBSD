#!/bin/sh
# Builds src/libc/environment.c for the host with instrumented malloc/free and
# environment_lock, verifying that allocation never happens under the lock and
# running concurrent setenv/getenv/unsetenv under ASan+UBSan.
#
#   sh tests/libc-environment-lock-host-test.sh
#
# The last line is `libc-environment-lock-host-test: PASS` or `FAIL` (exit 1);
# exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${WORK:-$ROOT/build/tmp/libc-environment-lock}
NAME=libc-environment-lock-host-test
CC=${CC:-cc}
mkdir -p "$WORK" || exit 2
WORK=$(cd "$WORK" && pwd) || exit 2
export TMPDIR="$WORK"

LIBRARY_FLAGS="-std=gnu11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer -Wall -Wextra -Werror -fno-pie -nostdinc -isystem $ROOT/include/libc -I$ROOT -I$ROOT/include -I$ROOT/src/libc -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64"
RENAMES="-Denviron=zed_environ -Denvironment_start=zed_environment_start -Dgetenv=zed_getenv -Dsetenv=zed_setenv -Dunsetenv=zed_unsetenv -Dputenv=zed_putenv -Dclearenv=zed_clearenv -Dmalloc=test_malloc -Dfree=test_free"

"$CC" $LIBRARY_FLAGS $RENAMES -c "$ROOT/src/libc/environment.c" -o "$WORK/environment.o" || exit 2
"$CC" -std=gnu11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer -Wall -Wextra -Werror -fno-pie -pthread -c "$ROOT/tests/$NAME.c" -o "$WORK/test.o" || exit 2
"$CC" -no-pie -fsanitize=address,undefined -pthread "$WORK/test.o" "$WORK/environment.o" -o "$WORK/test" || exit 2

if timeout 60 env ASAN_OPTIONS=detect_leaks=0 "$WORK/test"; then
	echo "$NAME: PASS"
	exit 0
fi
echo "$NAME: FAIL"
exit 1
