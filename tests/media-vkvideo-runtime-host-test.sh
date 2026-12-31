#!/bin/sh
# Checks, under ASan and UBSan, the records and bytes libmedia's Vulkan Video
# runtime gives Vulkan for H.264 and H.265 pictures, and its session and
# capability admission.  The runtime's source is part of the test and its
# entry points are the test's own, so no Vulkan library is needed.
# Last line: media-vkvideo-runtime-host-test: PASS or FAIL.
#   sh tests/media-vkvideo-runtime-host-test.sh [OUT]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
if [ $# -ge 1 ]; then
	case "$1" in
	/*) OUT=$1 ;;
	*) OUT=$PWD/$1 ;;
	esac
else
	OUT=$ROOT/build/tests/media-vkvideo-runtime
fi
CC=${CC:-cc}
name=media-vkvideo-runtime-host-test
mkdir -p "$OUT/include" "$ROOT/build/tmp" || exit 1
TMPDIR=${TMPDIR:-$ROOT/build/tmp}
export TMPDIR

# The headers of the tree's Vulkan, which libmedia is written against, in a
# directory of their own so that the C library's do not hide the host's.
if [ ! -e "$OUT/include/vulkan" ]; then
	ln -s "$ROOT/include/libc/vulkan" "$OUT/include/vulkan" || exit 1
fi
sources=$(cd "$ROOT" && printf 'include userland/desktop/libmedia/sources.mk\nall:\n\t@echo $(filter-out %%/video/vkvideo-runtime.c,$(LIBMEDIA_SOURCES))\n' | make -s -f -)
[ -n "$sources" ] || { echo "$name: FAIL (sources)"; exit 1; }

# A context made by hand holds the references one picture uses, where the
# runtime keeps them apart from the references it keeps.
defines=
if grep -q 'active_references' "$ROOT/userland/desktop/libmedia/video/vkvideo-runtime.c"; then
	defines=-DTEST_ACTIVE_REFERENCES
fi

# The test, which includes the runtime, linked with the rest of libmedia.
# shellcheck disable=SC2086
if ! (cd "$ROOT" && "$CC" -std=gnu11 -D_GNU_SOURCE $defines -O1 -g -Wall -Wextra -Werror \
    -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I. -I"$OUT/include" -idirafter include \
    tests/media-vkvideo-runtime-host-test.c $sources -lm -lpthread -ldl -o "$OUT/$name"); then
	echo "$name: FAIL (build)"
	exit 1
fi

if ! UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 timeout 120 "$OUT/$name"; then
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
exit 0
