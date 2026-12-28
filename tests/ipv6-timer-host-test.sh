#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Builds the kernel's IPv6 interfaces, routes and neighbor discovery with a
# virtual clock, with the address and undefined behavior sanitizers, and checks
# that every timer runs at its time whether the network worker is busy or
# sleeps until the deadline (tests/ipv6-timer-host-test.c).  It needs clang (or
# CC).
#   sh tests/ipv6-timer-host-test.sh OUTDIR [NETDIR [ARGS...]]
# NETDIR holds the stack to check, src/kern/net by default.  ARGS go to the
# test (--trace prints what each run did).
set -eu

root=$(cd -- "$(dirname -- "$0")/.." && pwd)
out=$1
net=${2:-$root/src/kern/net}
shift
[ $# -eq 0 ] || shift
cc=${CC:-clang}
mkdir -p "$out"

# The sources are built as the kernel builds them, against zedBSD's own
# headers, and linked with the host's C library.
flags="-std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all"
flags="$flags -ffreestanding -fno-builtin -nostdinc -isystem $("$cc" -print-resource-dir)/include"
flags="$flags -DKERN_UAPI_NATIVE -DKERN_KCRT_NATIVE -DHAL_ARCH_X86_64 -DHAL_BOARD_PCAT -DKERN_USER_ABI_LP64"
"$cc" $flags -I"$root/include" -I"$root/src" -I"$root" \
	"$root/tests/ipv6-timer-host-test.c" \
	"$net/ipv6.c" "$net/nd6.c" "$net/in6.c" "$net/in6-address.c" \
	"$net/in6-route.c" "$net/in6-neighbor.c" \
	-o "$out/ipv6-timer-host-test"
timeout 300 "$out/ipv6-timer-host-test" "$@"
