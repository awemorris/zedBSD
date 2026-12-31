#!/bin/sh
# Builds tests/browser-opus-record.c: libmedia's engine and libbrowser's
# page/mse.c with a sink that keeps the sound, under ASan and UBSan.
#
#   sh tests/browser-opus-record.sh OUTDIR
#
# The program is OUTDIR/browser-opus-record; exits 2 if it cannot build.
# Needs the Vulkan loader of the host.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/browser-opus-record}
CC=${CC:-cc}
name=browser-opus-record

mkdir -p "$OUT/inc/truetype" "$OUT/inc/keiland" "$OUT/inc/uapi" "$OUT/inc/vulkan" "$OUT/obj" || exit 2
OUT=$(cd "$OUT" && pwd) || exit 2
cp "$ROOT/include/libc/truetype/truetype.h" "$OUT/inc/truetype/" || exit 2
cp "$ROOT"/include/libc/keiland/keiland*.h "$OUT/inc/keiland/" || exit 2
cp "$ROOT"/include/uapi/*.h "$OUT/inc/uapi/" || exit 2
cp "$ROOT/include/libc/vulkan/vulkan_zedbsd.h" "$OUT/inc/vulkan/" || exit 2
# vulkan_zedbsd.h reads vulkan_core.h beside it: the host's, as the Linux build does.
cp /usr/include/vulkan/vulkan_core.h /usr/include/vulkan/vk_platform.h "$OUT/inc/vulkan/" || exit 2

cd "$ROOT" || exit 2
U=userland/desktop
list() {
	awk -v name="$2" '$1 == name && $2 == ":=" { take = 1 }
		take { print; if ($0 !~ /\\$/) exit }' "$ROOT/$1" | grep -o 'userland/[^ \\]*\.c'
}

# The sources the test changes are compiled with every warning an error, the others as they are.
strict="tests/browser-opus-record.c"
others="$U/libbrowser/page/mse.c $U/libbrowser/base/ranges.c $U/libbrowser/base/thread.c userland/tests/browser-threads/threads-posix.c $U/libmedia/media-os-posix.c"
for file in $(list $U/libmedia/sources.mk LIBMEDIA_SOURCES); do
	case " $others " in
	*" $file "*) ;;
	*) others="$others $file" ;;
	esac
done

flags="-std=gnu17 -D_GNU_SOURCE -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all
    -I$OUT/inc -I. -I$U/libmedia -I$U/libbrowser -Iapps/keiland/include"
compile() {
	compile_warnings=$1
	shift
	for file in $@; do
		printf '%s\n' "$file"
	done | xargs -P 3 -I @SRC@ sh -c '"$1" $2 $3 -c "$5" -o "$4/$(printf %s "$5" | tr / -).o"' \
	    compile "$CC" "$(echo $flags)" "$compile_warnings" "$OUT/obj" @SRC@
}
compile "-Wall -Wextra -Werror -Wno-format-truncation" $strict || { echo "$name: build failed"; exit 2; }
compile -w $others || { echo "$name: build failed"; exit 2; }
objects=
for file in $strict $others; do
	objects="$objects $OUT/obj/$(printf %s "$file" | tr / -).o"
done
"$CC" -fsanitize=address,undefined $objects -lvulkan -lpthread -ldl -lm -o "$OUT/$name" ||
	{ echo "$name: build failed"; exit 2; }
