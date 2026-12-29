#!/bin/sh
# Builds and runs tests/keiland-linux-ikvf-compat-host-test.c with
# apps/keiland/linux-ikvf/compat/compat.c.
#
# Use CC to select the compiler (glibc host compiler by default, or a musl
# cross-compiler) and RUNNER (for example qemu-riscv64) when running a
# cross-built binary.
#   sh tests/keiland-linux-ikvf-compat-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
cd "$(dirname -- "$0")/.."

out=${1:-build/tmp/keiland-linux-ikvf-compat}
mkdir -p "$out"

export ZEDBSD_DIRECT_PYTHON=1
export TMPDIR="$out"

cc_bin=${CC:-cc}
runner=${RUNNER:-}

"$cc_bin" -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-Iapps/keiland/linux-ikvf/compat/include \
	-include apps/keiland/linux-ikvf/compat/include/keiland-ikvf-compat.h \
	tests/keiland-linux-ikvf-compat-host-test.c \
	apps/keiland/linux-ikvf/compat/compat.c \
	-o "$out/test"

if [ -n "$runner" ]; then
	timeout 60 "$runner" "$out/test"
else
	timeout 60 "$out/test"
fi
