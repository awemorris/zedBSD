#!/bin/sh
# Builds libGLESv2's buffer.c for Linux with tests/gles-frame-memory-host-test.c, which stands in for the Vulkan
# calls it reaches, and runs the test, from the top of the tree.  Last line: gles-frame-memory-host-test: PASS or FAIL.
#   sh tests/gles-frame-memory-host-test.sh [OUTDIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
name=gles-frame-memory-host-test
out=${1:-build/tmp/$name}
case $out in
/*) ;;
*) out=$PWD/$out ;;
esac
lib=$out/linux
mkdir -p "$out" || exit 1

# The headers of the library's build.
copies=$(make -s -f apps/browser/linux/Makefile MIKUSCAPE_LINUX_BUILD="$lib" \
	--eval='print-copies: ; @echo $(LIBEGL_LINUX_HEADER_COPIES)' print-copies) ||
	{ echo "$name: FAIL (headers)"; exit 1; }
# The copies' names are split into words on purpose.
# shellcheck disable=SC2086
make -j3 -f apps/browser/linux/Makefile MIKUSCAPE_LINUX_BUILD="$lib" $copies > "$out/build.log" 2>&1 ||
	{ tail -20 "$out/build.log"; echo "$name: FAIL (headers)"; exit 1; }

# The file and the test; the functions the test does not reach are dropped with what they call.
# The Vulkan loader has the calls that are linked and not reached.
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -ffunction-sections -fdata-sections \
	-I"$lib/include" -Iapps/keiland/include -Iuserland/desktop/libglesv2 \
	tests/$name.c userland/desktop/libglesv2/buffer.c -Wl,--gc-sections -Wl,--wrap=malloc \
	-l:libvulkan.so.1 -o "$out/test" > "$out/test-build.log" 2>&1 || { cat "$out/test-build.log"; echo "$name: FAIL (build)"; exit 1; }

# The run.
if timeout 60 "$out/test"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
