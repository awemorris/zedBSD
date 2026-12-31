#!/bin/sh
# Builds tests/security-power-host-test.c with src/kern/power/sleep.c and
# src/kern/shutdown.c under ASan and UBSan and runs its scenarios, once with
# the security chips' calls and once without them.  From the top of the tree.
# Last line: PASS or FAIL.
#   sh tests/security-power-host-test.sh [WORKDIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
work=${1:-${TMPDIR:-build/tmp}/security-power}
mkdir -p "$work"
CC=${CC:-clang}

# $1: the program's name; the rest: the extra flags.
build() {
	name=$1
	shift
	"$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
	    -isystem "$("$CC" -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
	    -ffunction-sections -fdata-sections -Wl,--gc-sections \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -Iinclude -Iinclude/libc -Isrc "$@" \
	    src/kern/power/sleep.c src/kern/shutdown.c \
	    tests/security-power-host-test.c -o "$work/$name"
}

build test || { echo "FAIL (build)"; exit 1; }
build bare -DWITHOUT_CHIPS || { echo "FAIL (build without the chips)"; exit 1; }

failed=0
for program in test bare; do
	for name in $("$work/$program"); do
		if timeout 60 "$work/$program" "$name" >"$work/$program-$name.log" 2>&1; then
			tail -n 1 "$work/$program-$name.log"
		else
			echo "$program $name: FAIL ($(grep -m 1 FAIL "$work/$program-$name.log"))"
			failed=1
		fi
	done
done
if [ "$failed" -ne 0 ]; then
	echo "FAIL"
	exit 1
fi
echo "PASS"
