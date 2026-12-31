#!/bin/sh
# Checks, on the Linux host, that libmedia engines whose file did not open are
# closed at once: fifty closes within 0.2 seconds, and a thousand open-close
# rounds that all end.  Links tests/media-engine-close-host-test.c with the
# libmedia objects of the Linux browser build, which it builds first.
# Last line: media-engine-close-host-test: PASS or FAIL.
#   sh tests/media-engine-close-host-test.sh [WORK_DIR]
# BUILD is the engine's build directory (build/browser-linux).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=media-engine-close-host-test
build=${BUILD:-build/browser-linux}
work=${1:-$root/build/tmp/media-engine-close}
CC=${CC:-cc}
mkdir -p "$work" || exit 1

make -f apps/browser/linux/Makefile -j3 MIKUSCAPE_LINUX_BUILD="$build" browser >"$work/make.log" 2>&1 ||
	{ echo "$name: FAIL (engine build, see $work/make.log)"; exit 1; }

"$CC" -std=c11 -D_POSIX_C_SOURCE=200809L -O1 -g -Wall -Wextra -Werror -I"$root" \
    tests/media-engine-close-host-test.c \
    $(find "$build/obj/userland/desktop/libmedia" "$build/obj/userland/desktop/mediafile" -name "*.o") \
    -lvulkan -lpthread -ldl -lm -o "$work/$name" ||
	{ echo "$name: FAIL (build)"; exit 1; }

printf 'this is no movie, only words in a file\n' >"$work/broken.mp4"
if ! timeout 120 "$work/$name" "$work/broken.mp4"; then
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
