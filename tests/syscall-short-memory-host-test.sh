#!/bin/sh
# Builds and runs tests/syscall-short-memory-host-test.c against the real
# src/kern/syscall.c and src/kern/proc/signal.c on the host: the write calls
# with the heap refused.  It also checks how much of the kernel stack readv
# and writev take.
#
#   sh tests/syscall-short-memory-host-test.sh [WORKDIR]
#
# SHORT_MEMORY_TEST_SYSCALL_SOURCE and SHORT_MEMORY_TEST_SIGNAL_SOURCE
# name alternate copies of syscall.c and signal.c (used for mutation checks).
# SANITIZE=1 enables AddressSanitizer and UndefinedBehaviorSanitizer.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}

mkdir -p "$ROOT/build/tmp" || exit 1
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/syscall-short-memory.XXXXXX")}
mkdir -p "$WORK" || exit 1
echo "work directory: $WORK"

resource=$("$CC" -print-resource-dir) || exit 1
san_flags=
if [ "${SANITIZE:-0}" = 1 ]; then
	san_flags="-fsanitize=address,undefined -fno-omit-frame-pointer"
fi

flags="-std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc
    -isystem $resource/include -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64
    -DKERN_USER_ABI_LP64 -I$ROOT/include -I$ROOT/include/libc -I$ROOT/src
    -I$ROOT/src/kern/proc $san_flags"

syscall_flag=
if [ -n "${SHORT_MEMORY_TEST_SYSCALL_SOURCE:-}" ]; then
	syscall_flag="-DSHORT_MEMORY_TEST_SYSCALL_SOURCE=\"$SHORT_MEMORY_TEST_SYSCALL_SOURCE\""
fi

signal_src=${SHORT_MEMORY_TEST_SIGNAL_SOURCE:-"$ROOT/src/kern/proc/signal.c"}

"$CC" $flags -c "$signal_src" -o "$WORK/signal.o" || { echo "FAIL (build signal.o)"; exit 1; }
"$CC" $flags $syscall_flag -c "$ROOT/tests/syscall-short-memory-host-test.c" -o "$WORK/test.o" ||
	{ echo "FAIL (build test.o)"; exit 1; }
"$CC" -no-pie $san_flags -Wl,--unresolved-symbols=ignore-all \
	"$WORK/test.o" "$WORK/signal.o" -lpthread -o "$WORK/test" || { echo "FAIL (link)"; exit 1; }

# No function of readv and writev takes more than FRAME_MAX bytes of the kernel
# stack, so that a file system over a loop device has room below them.
FRAME_MAX=1536
plain="-std=gnu11 -O2 -Wall -Wextra -Werror -ffreestanding -nostdinc -fno-strict-aliasing
    -isystem $resource/include -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64
    -DKERN_USER_ABI_LP64 -I$ROOT/include -I$ROOT/include/libc -I$ROOT/src"
"$CC" $plain -fstack-usage -c "${SHORT_MEMORY_TEST_SYSCALL_SOURCE:-$ROOT/src/kern/syscall.c}" -o "$WORK/frame.o" ||
	{ echo "FAIL (build frame.o)"; exit 1; }
if ! awk -v max="$FRAME_MAX" '
    $1 ~ /vector/ { print $1, $2; seen++; if ($2 + 0 > max) bad = 1 }
    END { if (seen == 0 || bad) exit 1 }' "$WORK/frame.su"; then
	echo "FAIL (a frame of more than $FRAME_MAX bytes)"
	exit 1
fi

if ! timeout 60 "$WORK/test"; then
	echo "FAIL"
	exit 1
fi
echo "PASS"
