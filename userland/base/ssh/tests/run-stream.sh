#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Builds and runs the tests of ssh-client-session.c's standard output and
# error streams with the host compiler and sanitizers (no sshd required).
#
# usage: sh run-stream.sh OUT
#
# CC names the compiler (default cc).  Last line: run-stream: PASS or FAIL.

set -u

script_dir=$(cd "$(dirname "$0")" && pwd)
ssh_dir=$(cd "$script_dir/.." && pwd)
compiler=${CC:-cc}
if [ $# -ne 1 ]; then
	echo "usage: sh run-stream.sh OUT"
	exit 2
fi
mkdir -p "$1" || exit 1
out=$(cd "$1" && pwd -P)
work=$(mktemp -d "$out/run.XXXXXX") || exit 1
export TMPDIR="$work"

flags="-std=c89 -O1 -g -Wall -Wextra -Wpedantic -Werror -D_DEFAULT_SOURCE -fsanitize=address,undefined -fno-sanitize-recover=all"

mkdir -p "$work/bin" || exit 1
if ! timeout 600 $compiler $flags -I"$ssh_dir" \
	"$script_dir/test-stream.c" \
	"$ssh_dir/ssh-client-file.c" \
	"$ssh_dir/ssh-buf.c" \
	"$ssh_dir/ssh-common.c" \
	-o "$work/bin/test-stream" > "$work/build.log" 2>&1; then
	head -30 "$work/build.log"
	echo "run-stream: FAIL (building test-stream)"
	exit 1
fi

ASAN_OPTIONS=detect_leaks=1:exitcode=99
UBSAN_OPTIONS=halt_on_error=1:exitcode=99
export ASAN_OPTIONS UBSAN_OPTIONS

timeout 120 "$work/bin/test-stream" "$work" > "$work/run.log" 2>&1
status=$?
cat "$work/run.log"
if [ "$status" != 0 ] || grep -q "Sanitizer\|runtime error" "$work/run.log"; then
	echo "run-stream: FAIL"
	exit 1
fi
echo "run-stream: PASS"
exit 0
