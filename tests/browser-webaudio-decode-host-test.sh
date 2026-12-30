#!/bin/sh
# Checks the decoding of decodeAudioData (webaudio/decode.c) with mediafile and
# libmedia, under ASan and UBSan: WAVE, FLAC, MP3 and AAC files the test makes,
# and two thousand damaged copies of each.  Files of those formats found under
# userland/ and tests/ are decoded too.  It takes the Vulkan headers and library
# of the Linux build of the browser (apps/browser/linux/Makefile), which must
# have been made.
# Last line: browser-webaudio-decode-host-test: PASS or FAIL.
#   sh tests/browser-webaudio-decode-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
work=${1:-$root/build/tmp/browser-webaudio-decode-host-test}
name=browser-webaudio-decode-host-test
linux=$root/build/browser-linux
[ -f "$linux/lib/libvulkan.so.1" ] || { echo "$name: FAIL (build the browser first)"; exit 1; }
mkdir -p "$work/obj" || { echo "$name: FAIL (mkdir)"; exit 1; }

cc=${CC:-gcc}
library=userland/desktop/libbrowser
includes="-I. -Iapps/keiland/include -I$linux/include -I$library -Iuserland/desktop/libmedia"
cflags="-std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Wno-format-truncation -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer"

# libmedia's sources without its engine (the players' thread), and the graph code the buffer is of.
media=$(printf 'include userland/desktop/libmedia/sources.mk\nlist:\n\t@echo $(filter-out %%/engine.c,$(LIBMEDIA_SOURCES))\n' | make -s -f - list)
sources="tests/browser-webaudio-decode-host-test.c $library/webaudio/decode.c $library/webaudio/source.c $library/webaudio/graph.c
    $library/webaudio/bus.c $library/webaudio/param.c $library/webaudio/oscillator.c $library/webaudio/fourier.c
    $library/base/thread.c $library/base/once.c userland/tests/browser-threads/threads-posix.c $media"

objects=
for source in $sources; do
	object=$work/obj/$(echo "$source" | tr / _ | sed 's/\.c$/.o/')
	"$cc" $cflags $includes -c "$source" -o "$object" || { echo "$name: FAIL (build $source)"; exit 1; }
	objects="$objects $object"
done
"$cc" $cflags $objects -L"$linux/lib" -l:libvulkan.so.1 -Wl,-rpath,"$linux/lib" -lm -ldl -lpthread -o "$work/test" || {
	echo "$name: FAIL (link)"
	exit 1
}

failed=0
run() {
	label=$1
	shift
	env ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 timeout 900 "$work/test" "$@" >"$work/$label.out" 2>&1
	rc=$?
	grep -v '^MEDIA' "$work/$label.out" | tail -30
	if [ "$rc" -ne 0 ]; then
		echo "FAIL $label (exit $rc, see $work/$label.out)"
		failed=1
	else
		echo "PASS $label"
	fi
}

run made
run mutate mutate

# The files of each format the tree holds.
for kind in wav m4a aac mp3 flac; do
	found=$(find userland tests -name "*.$kind" | head -3)
	if [ -z "$found" ]; then
		echo "$kind: no file in the tree"
	else
		run "tree-$kind" $found
	fi
done

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
