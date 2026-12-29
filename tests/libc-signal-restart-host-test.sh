#!/bin/sh
# Builds src/libc/signal.c and src/libc/xsi-process.c for the host over a
# stand-in kernel sigaction table and runs libc-signal-restart-host-test.c.
#
#   sh tests/libc-signal-restart-host-test.sh
#
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
set -u

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
VARIANTS=${VARIANTS:-clang clang-san gcc gcc-san}
NAME=libc-signal-restart-host-test

mkdir -p "$ROOT/build/tmp" || exit 2
WORK=$(mktemp -d "$ROOT/build/tmp/libc-signal-restart.XXXXXX") || exit 2
export TMPDIR="$WORK"

LIBRARY_FLAGS="-std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -fno-builtin -fno-pie -nostdinc -isystem $ROOT/include/libc -I$ROOT -I$ROOT/include -I$ROOT/src/libc -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64"
SANITIZE="-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer"
SOURCES="$ROOT/src/libc/signal.c $ROOT/src/libc/xsi-process.c"

run() {
	variant=$1
	out=$WORK/$variant
	compiler=${variant%-san}
	extra=
	case $variant in
	*-san)
		extra=$SANITIZE
		;;
	esac
	mkdir -p "$out/names" || return 2

	defines=
	for source in $SOURCES; do
		plain=$out/names/$(basename "$source" .c).o
		"$compiler" $LIBRARY_FLAGS -c "$source" -o "$plain" || return 2
		for symbol in $(nm --defined-only -g "$plain" | awk 'NF == 3 && $3 !~ /^__libc_/ { print $3 }'); do
			defines="$defines -D$symbol=zed_$symbol"
		done
	done

	objects=
	for source in $SOURCES; do
		object=$out/$(basename "$source" .c).o
		"$compiler" $LIBRARY_FLAGS $extra $defines -c "$source" -o "$object" || return 2
		objects="$objects $object"
	done

	"$compiler" -std=gnu11 -O1 -g -Wall -Wextra -Werror -fno-pie $extra \
		-nostdinc -isystem "$ROOT/include/libc" -I"$ROOT" -I"$ROOT/include" \
		-DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 \
		-c "$ROOT/tests/$NAME.c" -o "$out/test.o" || return 2
	"$compiler" -no-pie $extra "$out/test.o" $objects -Wl,--unresolved-symbols=ignore-all -o "$out/test" || return 2
	timeout 30 "$out/test"
}

bad=0
for variant in $VARIANTS; do
	echo "== $variant"
	run "$variant"
	status=$?
	if [ "$status" -eq 2 ]; then
		echo "$NAME: cannot build with $variant"
		exit 2
	fi
	if [ "$status" -ne 0 ]; then
		bad=1
	fi
done

if [ "$bad" -eq 0 ]; then
	echo "$NAME: PASS"
	exit 0
fi
echo "$NAME: FAIL"
exit 1
