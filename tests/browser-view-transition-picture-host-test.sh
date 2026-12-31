#!/bin/sh
#
# A view transition picture drawn after its page's text system is gone, on the host: the
# engine's objects of the Linux build (apps/browser/linux/Makefile) linked
# with tests/browser-view-transition-picture-host-test.c.
#
#   sh tests/browser-view-transition-picture-host-test.sh
#
# The last line is "browser-view-transition-picture-host-test: PASS" or "... FAIL".
#
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
set -u

cd "$(dirname -- "$0")/.." || exit 1
root=$(pwd)
name=browser-view-transition-picture-host-test
out=build/tmp/$name
mkdir -p "$out"
compiler=${CC:-cc}
build=build/browser-linux

make -f apps/browser/linux/Makefile -j3 CC="$compiler" browser >"$out/make.log" 2>&1 ||
	{ echo "$name: FAIL (build, see $out/make.log)"; exit 1; }
objects=$(make -s -f apps/browser/linux/Makefile CC="$compiler" --eval='print-objects: ; @echo $(MIKUSCAPE_LINUX_ENGINE_OBJECTS)' print-objects) ||
	{ echo "$name: FAIL (the engine's objects)"; exit 1; }
lib=$build/lib

# The engine's objects are split on purpose.
# shellcheck disable=SC2086
$compiler -std=gnu11 -D_GNU_SOURCE -DVM_HEAP_NEW=1 -O1 -g -Wall -Wextra -Werror \
    -I. -Iapps/keiland/include -I"$build/include" -Iuserland/desktop/libbrowser \
    tests/$name.c userland/tests/browser-threads/threads-posix.c userland/desktop/libbrowser/bind/webgl-none.c userland/desktop/libbrowser/bind/webgpu-none.c $objects \
    -L"$lib" -l:libtruetype.so -l:libjpeg.so -l:libpng.so -l:libz.so -l:libgif.so -l:libvulkan.so.1 -lm -ldl -lpthread \
    -Wl,-rpath,"$root/$lib" -o "$out/test" >"$out/link.log" 2>&1 ||
	{ cat "$out/link.log"; echo "$name: FAIL (link)"; exit 1; }
timeout 300 "$out/test"
