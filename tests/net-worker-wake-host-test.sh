#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Builds core.c with a pthread-backed ThreadSanitizer harness
# (tests/net-worker-wake-host-test.c) and verifies empty-transition wakeups,
# input packet accounting, and no lost wakeups across 1,000,000 packets.
#   sh tests/net-worker-wake-host-test.sh OUTDIR [CORE_C]
set -eu

root=$(cd -- "$(dirname -- "$0")/.." && pwd)
out=$1
core=${2:-$root/src/kern/net/core.c}
cc=${CC:-clang}
mkdir -p "$out"

core_flags="-std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=thread -fno-sanitize-recover=all"
core_flags="$core_flags -ffreestanding -fno-builtin -nostdinc -isystem $("$cc" -print-resource-dir)/include"
core_flags="$core_flags -DKERN_UAPI_NATIVE -DKERN_KCRT_NATIVE -DHAL_ARCH_X86_64 -DHAL_BOARD_PCAT -DKERN_USER_ABI_LP64"
core_flags="$core_flags -ffunction-sections -fdata-sections -Dsched_yield=kern_sched_yield"

host_flags="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=thread -fno-sanitize-recover=all -pthread"

"$cc" $core_flags -I"$root/include" -I"$root/src" -I"$root" -c "$core" -o "$out/core.o"
"$cc" $host_flags -c "$root/tests/net-worker-wake-host-test.c" -o "$out/test.o"
"$cc" -fsanitize=thread -fno-sanitize-recover=all -pthread -Wl,--gc-sections \
	"$out/test.o" "$out/core.o" -o "$out/net-worker-wake-host-test"

timeout 60 "$out/net-worker-wake-host-test"
