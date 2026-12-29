#!/bin/sh
# Builds and runs tests/gpu-mmap-admission-host-test.c, the host test of the
# GPU core's mmap admission, destruction race, publication and device-loss
# paths.
#
#   sh tests/gpu-mmap-admission-host-test.sh [WORKDIR]
#
# Nothing is removed: the program stays in WORKDIR (default
# build/tmp/gpu-mmap-admission).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/gpu-mmap-admission}
CC=${CC:-clang}
mkdir -p "$WORK"

# The test includes gpu.c under the sanitizers; what these paths never call stays unresolved.
if ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror \
    -ffreestanding -nostdinc -isystem "$("$CC" -print-resource-dir)/include" \
    -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 \
    -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" -I"$ROOT/src/drivers/gpu" \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -no-pie -Wl,--unresolved-symbols=ignore-all \
    "$ROOT/tests/gpu-mmap-admission-host-test.c" -o "$WORK/test"; then
	echo "the test DID NOT BUILD"
	exit 1
fi

# Reports the test's own verdict.
ASAN_OPTIONS=detect_leaks=1 timeout 300 "$WORK/test"
