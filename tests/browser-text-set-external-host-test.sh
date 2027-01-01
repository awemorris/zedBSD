#!/bin/sh
# Checks that setting the whole of a text's characters tells the heap of them.
# Last line: browser-text-set-external-host-test: PASS or FAIL.
#   sh tests/browser-text-set-external-host-test.sh [BUILD]
# BUILD is a Linux browser build directory (default build/browser-linux-entry),
# built here.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
build=${1:-build/browser-linux-entry}
work=$root/build/tmp/browser-text-set-external
name=browser-text-set-external-host-test
mkdir -p "$work" || exit 1
export TMPDIR="$work"
make -s -j4 -f apps/browser/linux/Makefile CC=clang MIKUSCAPE_LINUX_BUILD="$build" \
    all > "$work/make.log" 2>&1 || { echo "$name: FAIL (build)"; exit 1; }
library=userland/desktop/libbrowser
objects=$(make -s -f apps/browser/linux/Makefile CC=clang MIKUSCAPE_LINUX_BUILD="$build" \
    --eval 'print-objs: ; @echo $(MIKUSCAPE_LINUX_ENGINE_OBJECTS)' print-objs)
flags="-O1 -g -std=gnu17 -Wall -Wextra -Werror -D_GNU_SOURCE -DVM_HEAP_NEW=1 -I. -Iapps/keiland/include -I$build/include -I$library -Iuserland/desktop/browser -Iuserland/desktop/libmedia"
# The engine's objects leave WebGL and WebGPU to the window's program.
made=
for source in tests/browser-text-set-external-host-test.c $library/bind/webgl-none.c $library/bind/webgpu-none.c; do
	object=$work/$(basename "$source" .c).o
	clang $flags -c "$source" -o "$object" || { echo "$name: FAIL (compile)"; exit 1; }
	made="$made $object"
done
clang -o "$work/test" $made $objects "$build/obj/userland/desktop/browser/shell/threads.o" \
    -Wl,-rpath,"$root/$build/lib" -L"$build/lib" \
    -l:libtruetype.so -l:libjpeg.so -l:libpng.so -l:libz.so -l:libgif.so -l:libvulkan.so.1 -l:libkeiland.so -lm -ldl -lpthread \
    || { echo "$name: FAIL (link)"; exit 1; }
if timeout 60 "$work/test"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
