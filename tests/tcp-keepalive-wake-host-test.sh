#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Builds the kernel's socket.c and tcp.c with the host test of
# tcp_keepalive_changed() wakeups (tests/tcp-keepalive-wake-host-test.c),
# with the address and undefined behavior sanitizers, and runs it.
#   sh tests/tcp-keepalive-wake-host-test.sh OUTDIR [SOCKET_C [TCP_C]]
set -eu

root=$(cd -- "$(dirname -- "$0")/.." && pwd)
out=$1
socket=${2:-$root/src/kern/net/socket.c}
tcp=${3:-$root/src/kern/net/tcp.c}
cc=${CC:-clang}
mkdir -p "$out"

flags="-std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all"
flags="$flags -ffreestanding -fno-builtin -nostdinc -isystem $("$cc" -print-resource-dir)/include"
flags="$flags -DKERN_UAPI_NATIVE -DKERN_KCRT_NATIVE -DHAL_ARCH_X86_64 -DHAL_BOARD_PCAT -DKERN_USER_ABI_LP64"
flags="$flags -ffunction-sections -fno-pie"
"$cc" $flags -no-pie -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all \
	-I"$root/include" -I"$root/src" -I"$root/src/kern/net" -I"$root" \
	"$root/tests/tcp-keepalive-wake-host-test.c" "$socket" "$tcp" \
	-o "$out/tcp-keepalive-wake-host-test"
timeout 60 "$out/tcp-keepalive-wake-host-test"
