#!/bin/sh
# Builds and runs tests/i915-pass-barrier-host-test.c: the two PIPE_CONTROLs
# of the i915 Vulkan executor's barrier after a render pass.
#
#   sh tests/i915-pass-barrier-host-test.sh [WORKDIR]
#
# Nothing is removed: everything goes in WORKDIR (default
# build/tmp/i915-pass-barrier-host-test).
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/i915-pass-barrier-host-test}
mkdir -p "$out" build/tmp
export TMPDIR="$PWD/build/tmp"

# The state file refers to more of the driver than the barrier reaches: the linker drops what is not used.
timeout 300 "${CC:-cc}" -std=gnu11 -O1 -g -Wall -Wextra -Werror \
	-DKERN_USER_ABI_LP64 -ffunction-sections -fdata-sections -Wl,--gc-sections \
	-Iinclude -Isrc -I. -idirafter include/libc \
	-o "$out/test" \
	tests/i915-pass-barrier-host-test.c \
	src/drivers/gpu/i915/vk/vk-state.c \
	src/drivers/gpu/i915/vk/vk-batch.c
timeout 60 "$out/test"
