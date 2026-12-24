#!/bin/sh
# Builds wc and cut of the tree for the host and compares what they write with
# expected values worked out by hand from POSIX and from the way the programs
# take a byte that is part of no character (one character; for wc it has no
# width and is part of a word).
#
#   sh tests/text-character-tools-host-test.sh [WORKDIR]
#
# The programs are compiled with the host's headers and use the host's UTF-8
# decoding.  Their reads go through tests/text-character-tools-host-shim.c, which
# reads an input again after it has ended, as not every C library refuses to,
# and can make a read fail.
# They run under AddressSanitizer and UndefinedBehaviorSanitizer; SANITIZE=0
# builds without them.  WC_MAIN and CUT_MAIN name another main.c of wc or cut to
# test with.  Each differing case is printed; the last line is
# `text-character-tools-host-test: PASS` or a failure.  Exits 2 if it cannot
# build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/text-character-tools}
CC=${CC:-cc}
SANITIZE=${SANITIZE:-1}
WC_MAIN=${WC_MAIN:-$ROOT/userland/base/wc/main.c}
CUT_MAIN=${CUT_MAIN:-$ROOT/userland/base/cut/main.c}
mkdir -p "$WORK/bin" "$WORK/files" || exit 2
WORK=$(cd "$WORK" && pwd) || exit 2
BIN=$WORK/bin

SAN="-g -O1"
if [ "$SANITIZE" != 0 ]; then
	SAN="$SAN -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
fi
FLAGS="-std=c11 -Wall -Wextra -Werror -D_GNU_SOURCE -I$ROOT -include $ROOT/tests/host-getprogname.h"
RENAME="-Dfread=zed_fread -Dgetc=zed_getc -Dferror=zed_ferror"
COMMON=$ROOT/userland/base/common

$CC $SAN $FLAGS -c "$ROOT/tests/text-character-tools-host-shim.c" -o "$WORK/shim.o" || exit 2
$CC $SAN $FLAGS $RENAME "$WC_MAIN" "$COMMON/command.c" "$WORK/shim.o" -o "$BIN/wc" || exit 2
$CC $SAN $FLAGS $RENAME "$CUT_MAIN" "$COMMON/command.c" "$COMMON/multibyte.c" "$WORK/shim.o" -o "$BIN/cut" || exit 2

cd "$WORK/files" || exit 2
export ASAN_OPTIONS=detect_leaks=0
exec 2>"$WORK/stderr.log"
bad=0
all=0

# check NAME WANT GOT: counts a case and prints it when GOT is not WANT.
check() {
	all=$((all + 1))
	if [ "$2" != "$3" ]; then
		bad=$((bad + 1))
		echo "DIFF $1: want [$2] got [$3]"
	fi
}

# w INPUT OPTIONS: the counts wc writes for INPUT (a printf format), with one space between them.
w() {
	printf "$1" | timeout 20 "$BIN/wc" $2 | tr -s ' ' | sed 's/^ //'
}

# c INPUT OPTION...: what cut writes for INPUT (a printf format).
c() {
	input=$1
	shift
	printf "$input" | timeout 20 "$BIN/cut" "$@"
}

# hx: its input as hexadecimal digits.
hx() {
	od -An -tx1 | tr -d ' \n'
}

# again INPUT ARGS: how often wc reads an input again after it has ended.
again() {
	printf "$1" | timeout 20 "$BIN/wc" $2 >/dev/null 2>"$WORK/again.log"
	cat "$WORK/again.log" >&2
	grep -c read-after-end "$WORK/again.log"
}

# cut_again INPUT ARGS: how often cut reads an input again after it has ended.
cut_again() {
	printf "$1" | timeout 20 "$BIN/cut" $2 >/dev/null 2>"$WORK/again.log"
	cat "$WORK/again.log" >&2
	grep -c read-after-end "$WORK/again.log"
}

export LC_ALL=C.UTF-8

# Characters, bytes and both.
check wc-m 4 "$(w 'あいう\n' -m)"
check wc-c 10 "$(w 'あいう\n' -c)"
check wc-mc '4 10' "$(w 'あいう\n' -mc)"
check wc-default '1 1 10' "$(w 'あいう\n' '')"
check wc-nul 3 "$(w 'a\0\303\251' -m)"
check wc-4byte 1 "$(w '\360\237\230\200' -m)"

# A byte that is part of no character is one character of its own.
check wc-bad 3 "$(w 'a\377b' -m)"
check wc-cut-short 3 "$(w 'a\343\201' -m)"
check wc-short-then-ascii '4 2' "$(w 'a\343\201b' -mL)"
check wc-short-then-char 3 "$(w '\343\201\343\201\202' -m)"
check wc-surrogate 3 "$(w '\355\240\200' -m)"
check wc-overlong 2 "$(w '\300\200' -m)"

# Words: white space of the locale, and a byte of no character is part of one.
check wc-ideographic-space 2 "$(w 'あ\343\200\200い' -w)"
check wc-bad-in-word 1 "$(w 'a\377b' -w)"
check wc-next-line-m 4 "$(w 'a\302\205b\n' -m)"

# The widest line: a wide character takes two columns, a combining one none.
check wc-L-wide 5 "$(w 'あいx\nab\n' -L)"
check wc-L-tab 9 "$(w 'あ\tx\n' -L)"
check wc-L-combining 1 "$(w 'e\314\201\n' -L)"
check wc-L-next-line 2 "$(w 'a\302\205b\n' -L)"
check wc-L-ideographic-space 4 "$(w 'a\343\200\200b\n' -L)"

# A character cut by the end of a read is put together with the next one.
for n in 4094 4095 4096 8190 8191 32765 32766 32767 32768 65535; do
	check "wc-chunk-$n" "$((n + 2))" "$({ head -c "$n" /dev/zero | tr '\0' a; printf 'あ\n'; } | timeout 20 "$BIN/wc" -m)"
done

# Each file and the total.
printf 'あ\n' >f1
printf 'いう\n' >f2
check wc-total '2 f1
3 f2
5 total' "$(timeout 20 "$BIN/wc" -m f1 f2 | sed 's/^ *//')"

# A read that fails is reported with its own reason, whatever is decoded after it.
printf 'a\377b\n' >failing
check wc-read-error 'wc: failing: Input/output error
1' "$(ZED_FAIL_READ=1 timeout 20 "$BIN/wc" -m failing 2>&1 >/dev/null; echo $?)"

check cut-read-error 'cut: failing: Input/output error
1' "$(ZED_FAIL_READ=1 timeout 20 "$BIN/cut" -c1 failing 2>&1 >/dev/null; echo $?)"
printf 'a\377b' >failing-open
check cut-read-error-open 'cut: failing-open: Input/output error
1' "$(ZED_FAIL_READ=1 timeout 20 "$BIN/cut" -c2 failing-open 2>&1 >/dev/null; echo $?)"

# A directory opens but cannot be read; the inputs after it are still counted and cut.
mkdir -p dir
for tool in 'wc -l' 'cut -c1'; do
	name=${tool%% *}
	options=${tool#* }
	check "$name-directory" "$name: dir: Is a directory
1" "$(timeout 20 "$BIN/$name" $options dir f1 2>&1 >/dev/null; echo $?)"
	check "$name-directory-stdin" "$name: standard input: Is a directory
1" "$(timeout 20 "$BIN/$name" $options <dir 2>&1 >/dev/null; echo $?)"
	check "$name-directory-twice" "$name: -: Is a directory
$name: -: Is a directory
1" "$(timeout 20 "$BIN/$name" $options - - <dir 2>&1 >/dev/null; echo $?)"
done
check cut-after-directory あ "$(timeout 20 "$BIN/cut" -c1 dir f1 2>/dev/null)"

# Output that cannot be written is an error, whether it is found at the end or before.
if [ -w /dev/full ]; then
	head -c 300000 /dev/zero | tr '\0' '\n' >many
	for tool in 'wc -l' 'cut -c1'; do
		name=${tool%% *}
		options=${tool#* }
		want="$name: write error: No space left on device
1"
		check "$name-full" "$want" "$(timeout 20 "$BIN/$name" $options f1 2>&1 >/dev/full; echo $?)"
		check "$name-full-stdin" "$want" "$(timeout 20 "$BIN/$name" $options <f1 2>&1 >/dev/full; echo $?)"
		check "$name-full-large" "$want" "$(timeout 20 "$BIN/$name" $options many 2>&1 >/dev/full; echo $?)"
	done
fi

# An input that has ended is not read again.
check wc-again 0 "$(again 'abc\n' -m)"
check wc-again-short 0 "$(again 'a\343\201' -m)"
check wc-again-twice 0 "$(again 'ab\n' '-c - -')"

# cut -c selects characters; a byte of no character is one of its own.
check cut-c2 い "$(c 'あいう\n' -c2)"
check cut-c-range いう "$(c 'あいう\n' -c2-)"
check cut-c-order あう "$(c 'あいう\n' -c3,1)"
check cut-c-two ab "$(c 'abc\n' -c1-2)"
check cut-c-complement あう "$(c 'あいう\n' -c2 --complement)"
check cut-c-outdelim 'あ:う' "$(c 'あいう\n' -c1,3 --output-delimiter=:)"
check cut-c-bad ff0a "$(c 'a\377b\n' -c2 | hx)"
check cut-c-short 810a "$(c 'a\343\201\n' -c3 | hx)"
check cut-c-nul-lines 'い え ' "$(c 'あい\0うえ\0' -z -c2 | tr '\0' ' ')"

# A list whose range ends at 0, or a dash with no number, selects nothing and
# is refused.
check cut-end-zero 'cut: fields and positions are numbered from 1
1' "$(c 'abc\n' -c3-0 2>&1; echo $?)"
check cut-open-end-zero 'cut: fields and positions are numbered from 1
1' "$(c 'abc\n' -c-0 2>&1; echo $?)"
check cut-dash 'cut: invalid byte, character or field list
1' "$(c 'abc\n' -c- 2>&1; echo $?)"
check cut-dash-later 'cut: invalid byte, character or field list
1' "$(c 'abc\n' -c1,- 2>&1; echo $?)"
check cut-dash-field 'cut: invalid byte, character or field list
1' "$(c 'a\tb\n' -f- 2>&1; echo $?)"
check cut-open-start ab "$(c 'abc\n' -c-2)"
check cut-same-ends b "$(c 'abc\n' -c2-2)"

# -b cuts bytes; with -n a character goes where its last byte goes.
check cut-b e30a "$(c 'あ\n' -b1 | hx)"
check cut-bn-first '' "$(c 'あい\n' -nb1-2)"
check cut-bn-whole あ "$(c 'あい\n' -nb1-5)"
check cut-bn-both あい "$(c 'あい\n' -nb2-6)"
check cut-bn-open い "$(c 'あい\n' -nb4-)"
check cut-bn-end い "$(c 'あい\n' -nb5-6)"
check cut-bn-two-ranges あ "$(c 'あい\n' -nb1-2,3)"
check cut-bn-outdelim 'あ:う' "$(c 'あいう\n' -nb1-3,7-9 --output-delimiter=:)"

# -f with a delimiter of several bytes, or of a byte that is part of no character.
check cut-d い "$(c 'あ、い、う\n' -d、 -f2)"
check cut-d-join 'あ、う' "$(c 'あ、い、う\n' -d、 -f1,3)"
check cut-d-rest 'い、う' "$(c 'あ、い、う\n' -d、 -f2-)"
check cut-d-outdelim 'あ:い' "$(c 'あ、い、う\n' -d、 -f1,2 --output-delimiter=:)"
check cut-d-end '[]' "[$(c 'あ、\n' -d、 -f2)]"
check cut-d-none あい "$(c 'あい\n' -d、 -f2)"
check cut-d-suppress '' "$(c 'あい\n' -s -d、 -f2)"
check cut-d-bad b "$(c 'a\377b\n' -d "$(printf '\377')" -f2)"
check cut-d-two 1 "$(c 'x\n' -dab -f1 2>/dev/null; echo $?)"
check cut-d-empty 1 "$(c 'x\n' -d '' -f1 2>/dev/null; echo $?)"

# cut does not read an input again once it has ended.
check cut-again 0 "$(cut_again 'ab\n' '-c1 - -')"
check cut-again-open-line 0 "$(cut_again 'abc' -c1)"

# The C locale has one byte to a character.
export LC_ALL=C
check c-wc-m 10 "$(w 'あいう\n' -m)"
check c-wc-L 0 "$(w 'あいう\n' -L)"
check c-wc-w 1 "$(w 'あ\343\200\200い' -w)"
check c-cut-c e30a "$(c 'あ\n' -c1 | hx)"
check c-cut-nb 820a "$(c 'あ\n' -nb3 | hx)"
check c-cut-d 1 "$(c 'x\n' -d、 -f1 2>/dev/null; echo $?)"
check c-cut-f 'b,c' "$(c 'a,b,c\n' -d, -f2-)"

# A sanitizer report on the program's stderr is a failure too (see stderr.log).
check sanitizer-reports 0 "$(grep -E -c 'runtime error|AddressSanitizer' "$WORK/stderr.log")"

if [ "$bad" != 0 ]; then
	echo "text-character-tools-host-test: FAIL ($bad of $all differ)"
	exit 1
fi
echo "text-character-tools-host-test: PASS ($all cases)"
