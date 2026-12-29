#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Builds icmp6.c with exact-sized heap packet buffers and the address and
# undefined behavior sanitizers, and checks Packet Too Big validation,
# table separation, expiry and purge (tests/icmp6-path-mtu-host-test.c).
#   sh tests/icmp6-path-mtu-host-test.sh OUTDIR [NETDIR]
set -eu

root=$(cd -- "$(dirname -- "$0")/.." && pwd)
out=$1
net=${2:-$root/src/kern/net}
cc=${CC:-clang}
mkdir -p "$out"

flags="-std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all"
flags="$flags -ffreestanding -fno-builtin -nostdinc -isystem $("$cc" -print-resource-dir)/include"
flags="$flags -DKERN_UAPI_NATIVE -DKERN_KCRT_NATIVE -DHAL_ARCH_X86_64 -DHAL_BOARD_PCAT -DKERN_USER_ABI_LP64"
"$cc" $flags -I"$root/include" -I"$root/src" -I"$net" -I"$root" \
	"$root/tests/icmp6-path-mtu-host-test.c" "$net/in6.c" \
	-o "$out/icmp6-path-mtu-host-test"
timeout 120 "$out/icmp6-path-mtu-host-test"
