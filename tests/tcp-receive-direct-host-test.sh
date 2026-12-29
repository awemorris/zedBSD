#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Builds the kernel's socket.c and tcp.c with the host test of direct TCP
# receives (tests/tcp-receive-direct-host-test.c), with the address and
# undefined behavior sanitizers, and runs it.  It needs clang (or CC).
#   sh tests/tcp-receive-direct-host-test.sh OUTDIR [SOCKET_C [TCP_C]]
set -eu

root=$(cd -- "$(dirname -- "$0")/.." && pwd)
out=$1
socket=${2:-$root/src/kern/net/socket.c}
tcp=${3:-$root/src/kern/net/tcp.c}
cc=${CC:-clang}
mkdir -p "$out"

# The kernel sources are built against zedBSD's own headers and linked with
# the host's C library; unreached symbols are dropped by section GC.
flags="-std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all"
flags="$flags -ffreestanding -fno-builtin -nostdinc -isystem $("$cc" -print-resource-dir)/include"
flags="$flags -DKERN_UAPI_NATIVE -DKERN_KCRT_NATIVE -DHAL_ARCH_X86_64 -DHAL_BOARD_PCAT -DKERN_USER_ABI_LP64"
flags="$flags -ffunction-sections -fno-pie"
"$cc" $flags -no-pie -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all \
	-I"$root/include" -I"$root/src" -I"$root/src/kern/net" -I"$root" \
	"$root/tests/tcp-receive-direct-host-test.c" "$socket" "$tcp" \
	-o "$out/tcp-receive-direct-host-test"
timeout 300 "$out/tcp-receive-direct-host-test"
