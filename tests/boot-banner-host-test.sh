#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Builds and runs the host test of the kernel's first two lines
# (tests/boot-banner-host-test.c), against src/kern/boot-banner.c and the
# kernel search of sysinst.  Each run works in a new directory under
# build/tmp.
#
#   sh tests/boot-banner-host-test.sh

tree=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$tree/build/tmp"
out=$(mktemp -d "$tree/build/tmp/boot-banner.XXXXXX") || { echo "boot-banner-host-test: FAIL (mktemp)"; exit 1; }
export TMPDIR="$out"

# sysinst includes zlib as <zlib/zlib.h>.
mkdir -p "$out/shim"
ln -s "$tree/include/libc/zlib" "$out/shim/zlib"

warnings="-Wall -Wextra -Werror"
flags="-std=gnu99 -D_GNU_SOURCE -DSYSINST_TEST_ENV -ffunction-sections -fdata-sections -I$tree -I$tree/userland/base/sysinst -I$out/shim"

cc -std=gnu89 $warnings -I"$tree/include" -DZEDBSD_VERSION='"1.0.0-beta2"' -c "$tree/src/kern/boot-banner.c" -o "$out/boot-banner.o" || { echo "boot-banner-host-test: FAIL (build boot-banner)"; exit 1; }
cc $flags -c "$tree/userland/base/sysinst/kernel.c" -o "$out/kernel.o" || { echo "boot-banner-host-test: FAIL (build sysinst)"; exit 1; }
cc $flags -idirafter "$tree/include" -c "$tree/tests/boot-banner-host-test.c" -o "$out/test.o" || { echo "boot-banner-host-test: FAIL (build test)"; exit 1; }
cc -Wl,--gc-sections "$out/test.o" "$out/kernel.o" "$out/boot-banner.o" -o "$out/test" || { echo "boot-banner-host-test: FAIL (link)"; exit 1; }
"$out/test" "$out" "$out/boot-banner.o"
