#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Host test of the iconv command with the C library's own conversion.
#
#   sh tests/base-iconv-host-test.sh

set -u
cd "$(dirname "$0")/.." || exit 1
tmp=$(mktemp -d "${TMPDIR:-build}/iconv.XXXXXX") || exit 1
tmp=$(cd "$tmp" && pwd)

# Builds the command with the library's conversion in place of the host's.
cc -std=c99 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -I. -include tests/host-getprogname.h \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    userland/base/iconv/main.c src/libc/iconv.c userland/base/common/command.c \
    -o "$tmp/iconv" || exit 1

failed=0

# check NAME STATUS WANTED-FILE [ARGUMENT...]: runs iconv on $tmp/in.
check()
{
	name=$1
	status=$2
	wanted=$3
	shift 3
	"$tmp/iconv" "$@" < "$tmp/in" > "$tmp/out" 2> "$tmp/err"
	got=$?
	if [ $got -ne "$status" ] || ! cmp -s "$tmp/out" "$wanted"; then
		echo "FAIL $name: status $got"
		cat "$tmp/err"
		failed=1
	fi
}

# Three-byte characters, whose length does not divide any read block.
awk 'BEGIN { printf "x"; for (i = 0; i < 20000; i++) printf "\343\201\202" }' > "$tmp/in"
cp "$tmp/in" "$tmp/long"
check "a long text of three-byte characters" 0 "$tmp/long"
check "both character sets named" 0 "$tmp/long" -f utf-8 -t UTF8
check "from the operand -" 0 "$tmp/long" -

# A character the target cannot hold.
printf 'a\343\201\202b' > "$tmp/in"
printf 'a' > "$tmp/want"
check "stops at a character ASCII cannot hold" 1 "$tmp/want" -t ASCII
printf 'ab' > "$tmp/want"
check "-c leaves it out" 0 "$tmp/want" -c -t ASCII
printf 'a?b' > "$tmp/want"
check "//TRANSLIT replaces it" 0 "$tmp/want" -t ASCII//TRANSLIT

# Input that is not valid, and input that ends inside a character.
printf 'ok\377no' > "$tmp/in"
printf 'ok' > "$tmp/want"
check "an invalid byte" 1 "$tmp/want" -s
[ ! -s "$tmp/err" ] || { echo "FAIL -s reported the character"; failed=1; }
printf 'ok\343\201' > "$tmp/in"
check "a cut character at the end" 1 "$tmp/want"

# A name the library does not know, and an empty input.
: > "$tmp/want"
check "an unknown character set" 2 "$tmp/want" -f NO-SUCH
: > "$tmp/in"
check "empty input" 0 "$tmp/want"

[ $failed -eq 0 ] || exit 1
echo "base-iconv: PASS"
