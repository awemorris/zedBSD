#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Builds and runs the packet-buf pool init host test with ASan and UBSan.
#   sh tests/packet-buf-pool-init-host-test.sh [OUTDIR]
set -eu

root=$(cd -- "$(dirname -- "$0")/.." && pwd)
cc=${CC:-gcc}
out=${1:-$(mktemp -d "${TMPDIR:-/tmp}/packet-buf-pool-init.XXXXXX")}
mkdir -p "$out"

"$cc" -std=gnu99 -O1 -g -Wall -Wextra -Werror \
	-DHAL_ARCH_X86_64 -DCONFIG_PACKET_BUF_POOL_COUNT=64U \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$root/include" -I"$root/src" \
	"$root/tests/packet-buf-pool-init-host-test.c" \
	-o "$out/packet-buf-pool-init-host-test"

"$out/packet-buf-pool-init-host-test"
