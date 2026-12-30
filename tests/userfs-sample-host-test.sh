#!/bin/sh
# Builds the example daemon userfs-sample with tests/userfs-sample-host-test.c,
# which stands in for libuserfs and plays the kernel, and runs it with gcc,
# clang and gcc -m32.
#
#   sh tests/userfs-sample-host-test.sh
#
# Nothing is removed: each run creates a new directory under build/tmp.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$ROOT" || exit 1

MIN_CHECKS=200
mkdir -p build/tmp
WORK=$(mktemp -d "$ROOT/build/tmp/userfs-sample.XXXXXX") || exit 1
echo "work directory: $WORK"

status=0
ran=0
for spec in "gcc:gcc:" "clang:clang:" "gcc-m32:gcc:-m32"; do
	tag=${spec%%:*}
	rest=${spec#*:}
	cc=${rest%%:*}
	arch=${rest#*:}
	command -v "$cc" >/dev/null 2>&1 || continue
	out="$WORK/$tag"
	mkdir -p "$out"
	flags="$arch -std=gnu11 -O0 -g -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -D_FILE_OFFSET_BITS=64 -I. -Iinclude"
	if ! "$cc" $flags -Dmain=sample_main -c userland/base/userfs-sample/main.c -o "$out/main.o" >"$out/build.log" 2>&1 ||
	    ! "$cc" $flags tests/userfs-sample-host-test.c "$out/main.o" userland/base/userfs-sample/journal.c \
	    -Wl,--wrap=journal_copy -lpthread -o "$out/test" >>"$out/build.log" 2>&1; then
		echo "$tag: FAIL (build, see $out/build.log)"
		status=1
		continue
	fi
	if ! TMPDIR="$out" timeout 60 "$out/test" >"$out/run.log" 2>&1; then
		echo "$tag: FAIL (run, see $out/run.log)"
		grep -m30 FAIL "$out/run.log"
		status=1
		continue
	fi
	checks=$(sed -n 's/^checks: //p' "$out/run.log")
	echo "$tag: ok (checks=$checks)"
	ran=$((ran + 1))
	if [ "${checks:-0}" -lt "$MIN_CHECKS" ]; then
		echo "$tag: FAIL (fewer than $MIN_CHECKS checks)"
		status=1
	fi
done

if [ "$status" -eq 0 ] && [ "$ran" -gt 0 ]; then
	echo "userfs-sample-host-test.sh: PASS"
else
	echo "userfs-sample-host-test.sh: FAIL"
	exit 1
fi
