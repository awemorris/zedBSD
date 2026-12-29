#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Builds the kernel's IPv6 fragmentation, neighbor queue, ICMP/ICMPv6 error,
# and UDP layers with exact-sized pool buffers, fault injection, and the
# address and undefined behavior sanitizers, then runs all IPv6 fragmentation
# and UDP port-unreachable host checks (tests/ipv6-frag-host-test.c).
#   sh tests/ipv6-frag-host-test.sh OUTDIR [NETDIR]
set -eu

root=$(cd -- "$(dirname -- "$0")/.." && pwd)
out=$1
net=${2:-$root/src/kern/net}
cc=${CC:-clang}
mkdir -p "$out"

flags="-std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all"
flags="$flags -ffreestanding -fno-builtin -nostdinc -isystem $("$cc" -print-resource-dir)/include"
flags="$flags -DKERN_UAPI_NATIVE -DKERN_KCRT_NATIVE -DHAL_ARCH_X86_64 -DHAL_BOARD_PCAT -DKERN_USER_ABI_LP64"
flags="$flags -DKERN_TEST_FAULTS -DCONFIG_PACKET_BUF_POOL_COUNT=1024U"
"$cc" $flags -I"$root/include" -I"$root/src" -I"$net" -I"$root" \
	"$root/tests/ipv6-frag-host-test.c" \
	"$net/ipv6.c" "$net/ipv6-frag.c" "$net/ipv6-ioctl.c" "$net/reassembly.c" \
	"$net/nd6.c" "$net/icmp6.c" "$net/icmp.c" \
	"$net/udp.c" "$net/inet-socket.c" \
	"$net/in6.c" "$net/in6-address.c" "$net/in6-route.c" "$net/in6-neighbor.c" \
	"$net/packet-buf.c" "$net/checksum.c" \
	-o "$out/ipv6-frag-host-test"
timeout 120 "$out/ipv6-frag-host-test"
