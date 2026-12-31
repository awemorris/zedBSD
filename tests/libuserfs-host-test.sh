#!/bin/sh
# Builds libuserfs with tests/libuserfs-host-test.c, whose ioctl, open,
# nanosleep, malloc, calloc and write wrappers play the kernel, and runs it with
# gcc, clang and gcc -m32.  The kernel's checks of replies and directory records
# (src/kern/fs/userfs-check.c) judge what the library sends.  The example daemon
# userfs-sample is only compiled.
#
#   sh tests/libuserfs-host-test.sh
#
# Nothing is removed: each run creates a new directory under build/tmp.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$ROOT" || exit 1

MIN_CHECKS=300
SOURCES="userland/base/libuserfs/session.c userland/base/libuserfs/answer.c userland/base/libuserfs/list.c"

mkdir -p build/tmp
WORK=$(mktemp -d "$ROOT/build/tmp/libuserfs.XXXXXX")
echo "work directory: $WORK"

fail() {
	echo "FAIL: $1"
	echo "checks: 0"
	echo "libuserfs-host-test.sh: FAIL"
	exit 1
}

for file in $SOURCES userland/base/userfs-sample/main.c userland/base/userfs-sample/journal.c src/kern/fs/userfs-check.c tests/libuserfs-host-test.c; do
	[ -f "$file" ] || fail "missing $file"
done

status=0
checks=0
ran=0
for spec in "gcc:gcc:" "clang:clang:" "gcc-m32:gcc:-m32"; do
	tag=${spec%%:*}
	rest=${spec#*:}
	cc=${rest%%:*}
	arch=${rest#*:}
	command -v "$cc" >/dev/null 2>&1 || continue
	out="$WORK/$tag"
	mkdir -p "$out"
	flags="$arch -std=gnu11 -O0 -g -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -I. -Iinclude -Isrc"
	if ! "$cc" $flags tests/libuserfs-host-test.c $SOURCES src/kern/fs/userfs-check.c \
	    -Wl,--wrap=ioctl,--wrap=open,--wrap=nanosleep,--wrap=malloc,--wrap=calloc,--wrap=write \
	    -lpthread -o "$out/test" >"$out/build.log" 2>&1; then
		echo "$tag: FAIL (build, see $out/build.log)"
		status=1
		continue
	fi
	if ! "$cc" $arch -std=c11 -fsyntax-only -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L -Iinclude \
	    userland/base/userfs-sample/main.c userland/base/userfs-sample/journal.c >"$out/sample.log" 2>&1; then
		echo "$tag: FAIL (userfs-sample, see $out/sample.log)"
		status=1
		continue
	fi
	if ! TMPDIR="$out" timeout 120 "$out/test" >"$out/run.log" 2>&1; then
		echo "$tag: FAIL (run, see $out/run.log)"
		grep -m10 FAIL "$out/run.log"
		status=1
		continue
	fi
	checks=$(sed -n 's/^checks: //p' "$out/run.log")
	echo "$tag: ok (checks=$checks)"
	ran=$((ran + 1))
	if [ "$checks" -lt "$MIN_CHECKS" ]; then
		echo "$tag: FAIL (fewer than $MIN_CHECKS checks)"
		status=1
	fi
done

if [ "$ran" -eq 0 ]; then
	status=1
fi
echo "checks: $checks"
if [ "$status" -eq 0 ]; then
	echo "libuserfs-host-test.sh: PASS"
else
	echo "libuserfs-host-test.sh: FAIL"
fi
exit "$status"
