#!/bin/sh
# Builds tests/libc-spawn-sigdefault-host-test.c against src/libc/posix.c and
# src/libc/signal.c for the host and runs it (BUG-849).
#
#   sh tests/libc-spawn-sigdefault-host-test.sh [POSIX_C [SIGNAL_C [WORKDIR]]]
#
# The two sources can be given (the mutation check does) and default to those
# of the tree.  Every public name the two files define is changed to zed_<name>
# so that the host's C library is left alone.  The last line is
# `libc-spawn-sigdefault-host-test: PASS` or `FAIL`; exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
POSIX_C=${1:-$ROOT/src/libc/posix.c}
SIGNAL_C=${2:-$ROOT/src/libc/signal.c}
WORK=${3:-$ROOT/build/tmp/libc-spawn-sigdefault}
mkdir -p "$WORK" || exit 2
CFLAGS="-std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-function -fno-builtin -fno-pie -nostdinc -isystem $ROOT/include/libc -I$ROOT/include -I$ROOT -I$ROOT/src/libc -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64"

# The names the two files define.
cc $CFLAGS -c "$POSIX_C" -o "$WORK/posix.o" || exit 2
cc $CFLAGS -c "$SIGNAL_C" -o "$WORK/signal.o" || exit 2
defs=
for name in $(nm --defined-only -g "$WORK/posix.o" "$WORK/signal.o" | awk 'NF == 3 { print $3 }' | sort -u); do
	defs="$defs -D$name=zed_$name"
done

# The test includes posix.c itself, to reach its static functions.
cc $CFLAGS -w $defs -DPOSIX_C_PATH="\"$POSIX_C\"" -c "$ROOT/tests/libc-spawn-sigdefault-host-test.c" -o "$WORK/test.o" || exit 2
cc $CFLAGS $defs -c "$SIGNAL_C" -o "$WORK/signal-zed.o" || exit 2
cc -no-pie "$WORK/test.o" "$WORK/signal-zed.o" -Wl,--unresolved-symbols=ignore-all -o "$WORK/test" || exit 2
"$WORK/test"
