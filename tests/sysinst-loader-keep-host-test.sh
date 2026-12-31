#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Builds and runs the host test of the copy of the boot loader that an upgrade
# keeps (tests/sysinst-loader-keep-host-test.c), against the sources of
# sysinst.  Each run works in a new directory under build/tmp.
#
#   sh tests/sysinst-loader-keep-host-test.sh

tree=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$tree/build/tmp"
out=$(mktemp -d "$tree/build/tmp/sysinst-loader-keep.XXXXXX") || { echo "sysinst-loader-keep-host-test: FAIL (mktemp)"; exit 1; }
export TMPDIR="$out"

# sysinst includes zlib as <zlib/zlib.h>.
mkdir -p "$out/shim"
ln -s "$tree/include/libc/zlib" "$out/shim/zlib"

flags="-std=gnu99 -D_GNU_SOURCE -DSYSINST_TEST_ENV -I$tree -I$tree/userland/base/sysinst -I$out/shim"

# The test takes base.c in itself; the rest is built beside it.
objects=
for source in "$tree"/userland/base/sysinst/*.c; do
	name=$(basename "$source" .c)
	case $name in
	base)
		continue
		;;
	main)
		rename=-Dmain=sysinst_main
		;;
	*)
		rename=
		;;
	esac
	cc $flags $rename -c "$source" -o "$out/$name.o" || { echo "sysinst-loader-keep-host-test: FAIL (build $name)"; exit 1; }
	objects="$objects $out/$name.o"
done
cc $flags -Wall -Werror -c "$tree/tests/sysinst-loader-keep-host-test.c" -o "$out/test.o" || { echo "sysinst-loader-keep-host-test: FAIL (build)"; exit 1; }
cc "$out/test.o" $objects -o "$out/test" || { echo "sysinst-loader-keep-host-test: FAIL (link)"; exit 1; }
timeout 60 "$out/test" "$out"
