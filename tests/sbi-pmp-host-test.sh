#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Builds and runs the check of the riscv64 machine-mode firmware's PMP
# settings (tests/sbi-pmp-host-test.c).
#
#     sh tests/sbi-pmp-host-test.sh WORKDIR [SOURCE_ROOT]
#
# WORKDIR is made if it is missing and nothing is removed from it.  The
# firmware is read from SOURCE_ROOT, by default this tree.  The last line is
# PASS or FAIL.

set -u

if [ $# -lt 1 ] || [ $# -gt 2 ]; then
	echo "usage: $0 WORKDIR [SOURCE_ROOT]" >&2
	exit 2
fi

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "${2:-$here/..}" && pwd) || exit 2
mkdir -p "$1" || exit 2
work=$(cd "$1" && pwd)
export TMPDIR="$work"

fail() {
	echo "FAIL: $*"
	exit 1
}

timeout 300 cc -std=gnu11 -g -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
	-I "$root" "$here/sbi-pmp-host-test.c" -o "$work/sbi-pmp-host-test" || fail "compile"
timeout 60 "$work/sbi-pmp-host-test" || fail "the test"
echo "PASS"
