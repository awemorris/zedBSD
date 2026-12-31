#!/bin/sh
# Builds and runs tests/ime-name-host-test.c (names that end with 野 against
# the particle の) with the Japanese engine sources on the host under
# AddressSanitizer and UndefinedBehaviorSanitizer, with a small table of words
# built from tests/ime-name-model.txt.
# Last line: ime-name-host-test: PASS or FAIL.
#
#   sh tests/ime-name-host-test.sh [WORKDIR]
#
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}
name=ime-name-host-test

mkdir -p "$ROOT/build/tmp"
if [ $# -ge 1 ]; then
	WORK=$1
	mkdir -p "$WORK"
else
	WORK=$(mktemp -d "$ROOT/build/tmp/ime-name.XXXXXX")
fi

cd "$ROOT"
D=userland/desktop/ime
SAN="-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer"

# The table, the everyday words and a dictionary with nothing in it.
/usr/bin/python3 -I "$D/dict/ja-model.py" tests/ime-name-model.txt "$WORK/table.model"
cat > "$WORK/supplement.skk" <<'EOF_WORDS'
;; okuri-ari entries.
;; okuri-nasi entries.
なか /中/
はは /母/
ははのひ /母の日/
EOF_WORDS
printf ';; okuri-ari entries.\n;; okuri-nasi entries.\n' > "$WORK/dict.skk"

$CC -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $SAN \
	-Iapps/keiland/include \
	-c userland/desktop/libkeiland/platform/thread-posix.c \
	-o "$WORK/thread-posix.o"

$CC -std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Wdeclaration-after-statement $SAN \
	-I"$D" -Iapps/keiland/include \
	"tests/$name.c" \
	"$D/output.c" "$D"/ja-*.c \
	"$WORK/thread-posix.o" -pthread -o "$WORK/test"

if ASAN_OPTIONS=detect_leaks=0 timeout 60 "$WORK/test" "$WORK"; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
