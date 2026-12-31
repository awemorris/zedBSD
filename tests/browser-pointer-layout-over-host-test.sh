#!/bin/sh
# Checks that a pointer that rests hears of what a layout brings under it, as if it had come to it: the elements under a
# removed one, under one that moved away, and a new one over it get their boundary events and :hover.  On the caller's
# thread and in a view of its own threads.  Last line: PASS or FAIL.
#   sh tests/browser-pointer-layout-over-host-test.sh [WORK_DIR]
# LIB_DIR names the directory of the libbrowser to test (default: build/browser-linux/lib).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=browser-pointer-layout-over-host-test
lib=${LIB_DIR:-$PWD/build/browser-linux/lib}
mkdir -p build/tmp
out=${1:-$(mktemp -d "$PWD/build/tmp/$name.XXXXXX")}
mkdir -p "$out"
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Iapps/keiland/include -I. "tests/$name.c" \
    userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib" -lbrowser -Wl,-rpath,"$lib" -Wl,-rpath-link,"$PWD/build/browser-linux/lib" -o "$out/test" || { echo "$name: FAIL (build)"; exit 1; }
bad=0
for threads in caller own; do
    timeout 60 "$out/test" $threads tests/browser-pointer-layout-over/page.html click:50,50 click:50,50 click:50,250 |
        grep '^T ' > "$out/$threads.got"
    diff tests/browser-pointer-layout-over/page.want "$out/$threads.got" || { echo "$threads: differs"; bad=1; }
done
[ $bad = 0 ] || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
