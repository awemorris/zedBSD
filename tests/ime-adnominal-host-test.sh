#!/bin/sh
# Builds and runs tests/ime-adnominal-host-test.c (the words that stand before
# a noun and never change, 小さな and 大きな among them) with the Japanese
# engine sources on the host under AddressSanitizer and
# UndefinedBehaviorSanitizer, with the dictionary and the table of words of
# the source tree.
# Last line: ime-adnominal-host-test: PASS or FAIL.
#
#   sh tests/ime-adnominal-host-test.sh [WORKDIR]
#
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}
name=ime-adnominal-host-test

mkdir -p "$ROOT/build/tmp"
if [ $# -ge 1 ]; then
	WORK=$1
	mkdir -p "$WORK"
else
	WORK=$(mktemp -d "$ROOT/build/tmp/ime-adnominal.XXXXXX")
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
	"$D/output.c" "$D"/ja-*.c \
	"$WORK/thread-posix.o" -pthread -o "$WORK/test"

if ASAN_OPTIONS=detect_leaks=0 timeout 60 "$WORK/test" "$D/dict/SKK-JISYO.ja" "$D/dict/ja.model" "$WORK/user.dict"; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
