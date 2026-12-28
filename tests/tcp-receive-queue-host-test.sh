#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Builds the kernel's socket.c with the host test of a stream's receive queue
# (tests/tcp-receive-queue-host-test.c), with the address and undefined
# behavior sanitizers, and runs it.  It needs clang (or CC).
#   sh tests/tcp-receive-queue-host-test.sh OUTDIR [SOCKET_C]
# SOCKET_C is the socket.c to check, src/kern/net/socket.c by default.
set -eu

root=$(cd -- "$(dirname -- "$0")/.." && pwd)
out=$1
socket=${2:-$root/src/kern/net/socket.c}
cc=${CC:-clang}
mkdir -p "$out"

# The sources are built as the kernel builds them, against zedBSD's own
# headers, and linked with the host's C library; what the test does not reach
# is dropped or left unresolved.
flags="-std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all"
flags="$flags -ffreestanding -fno-builtin -nostdinc -isystem $("$cc" -print-resource-dir)/include"
flags="$flags -DKERN_UAPI_NATIVE -DKERN_KCRT_NATIVE -DHAL_ARCH_X86_64 -DHAL_BOARD_PCAT -DKERN_USER_ABI_LP64"
flags="$flags -ffunction-sections -fno-pie"
"$cc" $flags -no-pie -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all \
	-I"$root/include" -I"$root/src" -I"$root" \
	"$root/tests/tcp-receive-queue-host-test.c" "$socket" \
	-o "$out/tcp-receive-queue-host-test"
timeout 300 "$out/tcp-receive-queue-host-test"
