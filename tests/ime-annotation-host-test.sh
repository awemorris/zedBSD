#!/bin/sh
# Builds and runs tests/ime-annotation-host-test.c (the notes of a learned
# SKK candidate) with the SKK engine sources on the host under
# AddressSanitizer and UndefinedBehaviorSanitizer.
# Last line: ime-annotation-host-test: PASS or FAIL.
#
#   sh tests/ime-annotation-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}
name=ime-annotation-host-test

mkdir -p "$ROOT/build/tmp"
if [ $# -ge 1 ]; then
	WORK=$1
	mkdir -p "$WORK"
else
	WORK=$(mktemp -d "$ROOT/build/tmp/ime-annotation.XXXXXX")
fi

cd "$ROOT"
D=userland/desktop/ime
SAN="-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer"

$CC -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $SAN \
	-Iapps/keiland/include \
	-c userland/desktop/libkeiland/platform/thread-posix.c \
	-o "$WORK/thread-posix.o"

$CC -std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Wdeclaration-after-statement $SAN \
	-I"$D" -Iapps/keiland/include \
	"tests/$name.c" \
	"$D/output.c" "$D/ja-kana.c" "$D/ja-romaji.c" \
	"$D/ja-dict.c" "$D/ja-user.c" "$D/skk-engine.c" \
	"$WORK/thread-posix.o" -pthread -o "$WORK/test"

if ASAN_OPTIONS=detect_leaks=0 timeout 60 "$WORK/test" "$WORK"; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
