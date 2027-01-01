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
FOLD_MAIN=${FOLD_MAIN:-$ROOT/userland/base/fold/main.c}
EXPAND_MAIN=${EXPAND_MAIN:-$ROOT/userland/base/expand/main.c}
UNEXPAND_MAIN=${UNEXPAND_MAIN:-$ROOT/userland/base/unexpand/main.c}
PR_MAIN=${PR_MAIN:-$ROOT/userland/base/pr/main.c}
FMT_MAIN=${FMT_MAIN:-$ROOT/userland/base/fmt/main.c}
UNIQ_MAIN=${UNIQ_MAIN:-$ROOT/userland/base/uniq/main.c}
JOIN_MAIN=${JOIN_MAIN:-$ROOT/userland/base/join/main.c}
PASTE_MAIN=${PASTE_MAIN:-$ROOT/userland/base/paste/main.c}
TR_MAIN=${TR_MAIN:-$ROOT/userland/base/tr/main.c}
SORT_MAIN=${SORT_MAIN:-$ROOT/userland/base/sort/main.c}
OD_MAIN=${OD_MAIN:-$ROOT/userland/base/od/main.c}
MULTIBYTE_SRC=${MULTIBYTE_SRC:-$ROOT/userland/base/common/multibyte.c}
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
$CC $SAN $FLAGS $RENAME "$CUT_MAIN" "$COMMON/command.c" "$MULTIBYTE_SRC" "$WORK/shim.o" -o "$BIN/cut" || exit 2
$CC $SAN $FLAGS $RENAME "$FOLD_MAIN" "$COMMON/command.c" "$MULTIBYTE_SRC" "$WORK/shim.o" -o "$BIN/fold" || exit 2
$CC $SAN $FLAGS $RENAME "$EXPAND_MAIN" "$ROOT/userland/base/expand/tabs.c" "$COMMON/command.c" "$MULTIBYTE_SRC" "$WORK/shim.o" -o "$BIN/expand" || exit 2
$CC $SAN $FLAGS $RENAME "$UNEXPAND_MAIN" "$ROOT/userland/base/expand/tabs.c" "$COMMON/command.c" "$MULTIBYTE_SRC" "$WORK/shim.o" -o "$BIN/unexpand" || exit 2
$CC $SAN $FLAGS $RENAME "$PR_MAIN" "$COMMON/command.c" "$MULTIBYTE_SRC" "$WORK/shim.o" -o "$BIN/pr" || exit 2
$CC $SAN $FLAGS $RENAME "$FMT_MAIN" "$COMMON/command.c" "$MULTIBYTE_SRC" "$WORK/shim.o" -o "$BIN/fmt" || exit 2
$CC $SAN $FLAGS $RENAME "$UNIQ_MAIN" "$COMMON/command.c" "$MULTIBYTE_SRC" "$WORK/shim.o" -o "$BIN/uniq" || exit 2
$CC $SAN $FLAGS $RENAME "$JOIN_MAIN" "$COMMON/command.c" "$MULTIBYTE_SRC" "$WORK/shim.o" -o "$BIN/join" || exit 2
$CC $SAN $FLAGS $RENAME "$PASTE_MAIN" "$COMMON/command.c" "$MULTIBYTE_SRC" "$WORK/shim.o" -o "$BIN/paste" || exit 2
$CC $SAN $FLAGS $RENAME "$TR_MAIN" "$COMMON/command.c" "$MULTIBYTE_SRC" "$WORK/shim.o" -o "$BIN/tr" || exit 2
$CC $SAN $FLAGS $RENAME "$SORT_MAIN" "$COMMON/command.c" "$MULTIBYTE_SRC" "$WORK/shim.o" -o "$BIN/sort" || exit 2
$CC $SAN $FLAGS $RENAME "$OD_MAIN" "$COMMON/command.c" "$WORK/shim.o" -o "$BIN/od" || exit 2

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

# run_tool TOOL INPUT OPTION...: what TOOL writes for INPUT (a printf format).
run_tool() {
	tool=$1
	input=$2
	shift 2
	printf "$input" | timeout 20 "$BIN/$tool" "$@"
}

# tool_again TOOL INPUT ARGS: how often TOOL reads an input again after it has ended.
tool_again() {
	tool=$1
	input=$2
	shift 2
	printf "$input" | timeout 20 "$BIN/$tool" "$@" >/dev/null 2>"$WORK/again.log"
	cat "$WORK/again.log" >&2
	grep -c read-after-end "$WORK/again.log"
}

# slow_pipe HEX TOOL OPTION...: feeds HEX bytes one byte at a time over a pipe to TOOL.
slow_pipe() {
	hex=$1
	tool=$2
	shift 2
	/usr/bin/python3 -c '
import os, sys, time
data = bytes.fromhex(sys.argv[1])
for b in data:
    os.write(1, bytes([b]))
    time.sleep(0.001)
' "$hex" | timeout 20 "$BIN/$tool" "$@"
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

# fold: column width, combining marks, wide characters, -s, -b, invalid bytes and NUL.
check fold-wide-5 '漢字
漢' "$(run_tool fold '漢字漢' -w 5)"
check fold-wide-exact '漢字' "$(run_tool fold '漢字' -w 4)"
check fold-wide-short '漢
字' "$(run_tool fold '漢字' -w 3)"
check fold-accent 'éé
é' "$(run_tool fold '\303\251\303\251\303\251' -w 2)"
check fold-combining 'é
a' "$(run_tool fold 'e\314\201a' -w 1)"
check fold-emoji '😀
a' "$(run_tool fold '\360\237\230\200a' -w 2)"
check fold-too-wide '漢
a' "$(run_tool fold '漢a' -w 1)"
check fold-spaces e6bca2e5ad97200ae6bca2e5ad970ae6bca2 "$(run_tool fold '漢字 漢字漢' -s -w 5 | hx)"
check fold-bytes e6bc0aa20a "$(run_tool fold '漢\n' -b -w 2 | hx)"
check fold-bad 61ff0a62 "$(run_tool fold 'a\377b' -w 2 | hx)"
check fold-short-eof 61e60abc "$(run_tool fold 'a\346\274' -w 2 | hx)"
check fold-short-then-valid e6bce6bca2 "$(run_tool fold '\346\274\346\274\242' -w 4 | hx)"
check fold-short-then-valid-wrap e6bc0ae6bca2 "$(run_tool fold '\346\274\346\274\242' -w 3 | hx)"
check fold-nul 61000a62 "$(run_tool fold 'a\0b' -w 2 | hx)"
check fold-slow-pipe '漢字
漢' "$(slow_pipe e6bca2e5ad97e6bca2 fold -w 5)"
check fold-again 0 "$(tool_again fold 'a\346\274' -w 5)"

# expand: column width, combining marks, wide characters, backspace, invalid bytes and NUL.
check expand-wide '漢      x' "$(run_tool expand '漢\tx')"
check expand-wide-t4 '漢  x' "$(run_tool expand '漢\tx' -t 4)"
check expand-accent 'é       x' "$(run_tool expand '\303\251\tx')"
check expand-combining 'é       x' "$(run_tool expand 'e\314\201\tx')"
check expand-emoji '😀      x' "$(run_tool expand '\360\237\230\200\tx')"
check expand-exact-8 '漢字漢字        x' "$(run_tool expand '漢字漢字\tx')"
check expand-backspace e6bca2082020202020202078 "$(run_tool expand '漢\b\tx' | hx)"
check expand-bad ff2020202020202078 "$(run_tool expand '\377\tx' | hx)"
check expand-short-eof e6bc "$(run_tool expand '\346\274' | hx)"
check expand-short-then-valid e6bce6bca22020202078 "$(run_tool expand '\346\274\346\274\242\tx' | hx)"
check expand-nul 002020202020202078 "$(run_tool expand '\0\tx' | hx)"
check expand-slow-pipe '漢      x' "$(slow_pipe e6bca20978 expand)"
check expand-again 0 "$(tool_again expand 'a\346\274')"

# unexpand: column width, combining marks, wide characters, invalid bytes and NUL.
check unexpand-wide e6bca209780a "$(run_tool unexpand '漢      x\n' -a | hx)"
check unexpand-wide-short e6bca22020202020780a "$(run_tool unexpand '漢     x\n' -a | hx)"
check unexpand-accent c3a909780a "$(run_tool unexpand '\303\251       x\n' -a | hx)"
check unexpand-combining 65cc8109780a "$(run_tool unexpand 'e\314\201       x\n' -a | hx)"
check unexpand-emoji f09f988009780a "$(run_tool unexpand '\360\237\230\200      x\n' -a | hx)"
check unexpand-bad ff09780a "$(run_tool unexpand '\377       x\n' -a | hx)"
check unexpand-short-eof e6bc "$(run_tool unexpand '\346\274' -a | hx)"
check unexpand-short-then-valid e6bce6bca209780a "$(run_tool unexpand '\346\274\346\274\242    x\n' -a | hx)"
check unexpand-nul 0009780a "$(run_tool unexpand '\0       x\n' -a | hx)"
check unexpand-slow-pipe e6bca209780a "$(slow_pipe e6bca2202020202020780a unexpand -a | hx)"
check unexpand-again 0 "$(tool_again unexpand 'a\346\274' -a)"

# pr: column truncation, cell padding by display columns, -i tabify, -m merge, invalid bytes, and rejecting multibyte option args.
check pr-col-pad e6bca2e5ad972020e5ad970a "$(run_tool pr '漢字\n字\n' -t -2 -w 11 | hx)"
check pr-col-cut-wide e6bca2e5ad972020e5ad970a "$(run_tool pr '漢字漢\n字\n' -t -2 -w 11 | hx)"
check pr-col-exact e6bca2e5ad9720e5ad970a "$(run_tool pr '漢字\n字\n' -t -2 -w 9 | hx)"
check pr-col-accent c3a9c3a9c3a9c3a920780a "$(run_tool pr '\303\251\303\251\303\251\303\251\nx\n' -t -2 -w 9 | hx)"
check pr-col-combining 65cc8161202020780a "$(run_tool pr 'e\314\201a\nx\n' -t -2 -w 9 | hx)"
check pr-col-emoji f09f9880202020780a "$(run_tool pr '\360\237\230\200\nx\n' -t -2 -w 9 | hx)"
check pr-tabify e6bca209780a "$(run_tool pr '漢      x\n' -t -i | hx)"
check pr-bad 61ff202020780a "$(run_tool pr 'a\377\nx\n' -t -2 -w 9 | hx)"
check pr-short 61e6bc2020780a "$(run_tool pr 'a\346\274\nx\n' -t -2 -w 9 | hx)"
printf '漢字\n' >pr_m1
printf '字\n' >pr_m2
check pr-merge e6bca2e5ad972020e5ad970a "$(timeout 20 "$BIN/pr" -t -m -w 11 pr_m1 pr_m2 | hx)"
check pr-mb-opt-s 1 "$(run_tool pr 'a\n' -t -s漢 >/dev/null 2>&1; echo $?)"
check pr-mb-opt-e 1 "$(run_tool pr 'a\n' -t -e漢 >/dev/null 2>&1; echo $?)"
check pr-mb-opt-i 1 "$(run_tool pr 'a\n' -t -i漢 >/dev/null 2>&1; echo $?)"
check pr-mb-opt-n 1 "$(run_tool pr 'a\n' -t -n漢 >/dev/null 2>&1; echo $?)"

# fmt: column width, combining marks, wide characters, 1-unit lookahead across newline, invalid bytes and NUL.
check fmt-wide e6bca2e5ad97200ae6bca2e5ad97200ae6bca2e5ad97200a "$(run_tool fmt '漢字 漢字 漢字\n' -w 5 | hx)"
check fmt-wide-fit e6bca2e5ad972061200a "$(run_tool fmt '漢字 a\n' -w 6 | hx)"
check fmt-accent c3a9c3a9200ac3a9c3a9200a "$(run_tool fmt '\303\251\303\251 \303\251\303\251\n' -w 3 | hx)"
check fmt-accent-fit c3a9c3a92061200a "$(run_tool fmt '\303\251\303\251 a\n' -w 4 | hx)"
check fmt-combining 65cc812065cc81200a "$(run_tool fmt 'e\314\201 e\314\201\n' -w 3 | hx)"
check fmt-emoji f09f9880200af09f9880200a "$(run_tool fmt '\360\237\230\200 \360\237\230\200\n' -w 3 | hx)"
check fmt-para e6bca20a0ae5ad97200a "$(run_tool fmt '漢\n\n字\n' -w 5 | hx)"
check fmt-lookahead-mb e6bca220e5ad97200a "$(run_tool fmt '漢\n字\n' -w 10 | hx)"
check fmt-bad 61ff200a62200a "$(run_tool fmt 'a\377 b\n' -w 3 | hx)"
check fmt-short-eof 61e6bc0a "$(run_tool fmt 'a\346\274' -w 10 | hx)"
check fmt-short-then-valid e6bce6bca2200a78200a "$(run_tool fmt '\346\274\346\274\242 x\n' -w 5 | hx)"
check fmt-nul 6100200a62200a "$(run_tool fmt 'a\0 b\n' -w 3 | hx)"
check fmt-slow-pipe e6bca2e5ad97200ae5ad97200a "$(slow_pipe e6bca2e5ad970ae5ad970a fmt -w 5 | hx)"
check fmt-again 0 "$(tool_again fmt 'a\346\274' -w 10)"

# uniq: -s and -w count characters, -i folds wide case (even across byte lengths), invalid bytes compare by byte.
check uniq-s-wide '漢a' "$(run_tool uniq '漢a\n字a\n' -s 1)"
check uniq-s-emoji '😀a' "$(run_tool uniq '\360\237\230\200a\n\303\251a\n' -s 1)"
check uniq-s-combining 'éx' "$(run_tool uniq 'e\314\201x\nabx\n' -s 2)"
check uniq-s-bad 61ff780a "$(run_tool uniq 'a\377x\nb\346x\n' -s 2 | hx)"
check uniq-s-nul 6100780a "$(run_tool uniq 'a\0x\nb\0x\n' -s 2 | hx)"
check uniq-f-s 'k 漢a' "$(run_tool uniq 'k 漢a\nk 字a\n' -f 1 -s 2)"
check uniq-w-wide '漢x' "$(run_tool uniq '漢x\n漢y\n' -w 1)"
check uniq-w-diff '漢x
漢y' "$(run_tool uniq '漢x\n漢y\n' -w 2)"
check uniq-w-emoji '😀a' "$(run_tool uniq '\360\237\230\200a\n\360\237\230\200b\n' -w 1)"
check uniq-i-accent 'éa' "$(run_tool uniq '\303\251a\n\303\211A\n' -i)"
check uniq-i-diff-len 'Ka' "$(run_tool uniq '\342\204\252a\nKA\n' -i)"
check uniq-i-w-diff-len 'Kx' "$(run_tool uniq '\342\204\252x\nky\n' -i -w 1)"
check uniq-i-bad-same 61ff0a "$(run_tool uniq 'a\377\nA\377\n' -i | hx)"
check uniq-i-bad-diff 61ff0a41fe0a "$(run_tool uniq 'a\377\nA\376\n' -i | hx)"
check uniq-short-eof 61e6bc0a "$(run_tool uniq 'a\346\274\na\346\274' | hx)"

# join: -t takes one multibyte character or one invalid byte, rejects empty or 2+ characters.
printf 'k、a\n' >j1
printf 'k、b\n' >j2
check join-t-mb 'k、a、b' "$(timeout 20 "$BIN/join" -t、 j1 j2)"
printf 'k\360\237\230\200a\n' >je1
printf 'k\360\237\230\200b\n' >je2
check join-t-emoji 'k😀a😀b' "$(timeout 20 "$BIN/join" -t "$(printf '\360\237\230\200')" je1 je2)"
printf 'k\377a\n' >jb1
printf 'k\377b\n' >jb2
check join-t-bad 6bff61ff620a "$(timeout 20 "$BIN/join" -t "$(printf '\377')" jb1 jb2 | hx)"
check join-t-two 1 "$(timeout 20 "$BIN/join" -t、、 j1 j2 >/dev/null 2>&1; echo $?)"
check join-t-empty 1 "$(timeout 20 "$BIN/join" -t '' j1 j2 >/dev/null 2>&1; echo $?)"

# paste: -d cycles through multibyte characters, escapes, and invalid bytes.
printf 'a\nc\n' >p1
printf 'b\nd\n' >p2
printf 'x\ny\n' >p3
check paste-d-mb 'a、b😀x
c、d😀y' "$(timeout 20 "$BIN/paste" -d '、😀' p1 p2 p3)"
check paste-s-mb 'a、c' "$(timeout 20 "$BIN/paste" -s -d '、' p1)"
check paste-d-escapes 'a	b、x' "$(timeout 20 "$BIN/paste" -d '\t、' p1 p2 p3 | head -n 1)"
check paste-d-zero 'ab、x' "$(timeout 20 "$BIN/paste" -d '\0、' p1 p2 p3 | head -n 1)"
check paste-d-bad 61ff62e6bca2780a "$(timeout 20 "$BIN/paste" -d "$(printf '\377漢')" p1 p2 p3 | head -n 1 | hx)"

# tr: UTF-8 code points, escapes, ranges, classes, complement, squeeze, invalid bytes, NUL, and last-wins.
check tr-accent 'Ea' "$(run_tool tr '\303\251a\n' 'é' 'E')"
check tr-wide '字a' "$(run_tool tr '漢a\n' '漢' '字')"
check tr-emoji 'Xa' "$(run_tool tr '\360\237\230\200a\n' '😀' 'X')"
check tr-combining 'eXa' "$(run_tool tr 'e\314\201a\n' "$(printf '\314\201')" 'X')"
check tr-octal-utf8 'x' "$(run_tool tr '\303\251\n' '\303\251' 'x')"
check tr-upper-lower 'àé' "$(run_tool tr '\303\200\303\211\n' '[:upper:]' '[:lower:]')"
check tr-lower-upper 'ÀÉ' "$(run_tool tr '\303\240\303\251\n' '[:lower:]' '[:upper:]')"
check tr-class-aligned 'àé2' "$(run_tool tr '\303\200\303\2111\n' '[:upper:]1' '[:lower:]2')"
check tr-range-mb 'abc' "$(run_tool tr 'あぃい\n' 'あ-い' 'a-c')"
check tr-range-rev 1 "$(run_tool tr 'a\n' 'い-あ' 'a-c' >/dev/null 2>&1; echo $?)"
check tr-repeat '漢字漢' "$(run_tool tr 'abc\n' 'a-c' '[漢*1][字*1]漢')"
check tr-fill '漢漢漢' "$(run_tool tr 'abc\n' 'a-c' '[漢*]')"
check tr-last-wins 'YW' "$(run_tool tr 'a\303\251\n' 'aaéé' 'XYZW')"
check tr-cd-wide 'a' "$(run_tool tr '漢a\n' -cd 'a-z\n')"
check tr-cd-bad 'ab' "$(run_tool tr 'a\377\346\274b\n' -cd 'a-z\n')"
check tr-keep-bad 41ff620a "$(run_tool tr 'a\377b\n' 'a' 'A' | hx)"
check tr-short-eof 41e6bc "$(run_tool tr 'a\346\274' 'a' 'A' | hx)"
check tr-squeeze-mb '漢é' "$(run_tool tr '漢漢\303\251\303\251\n' -s '漢é')"
check tr-nul 'aXb' "$(run_tool tr 'a\0b\n' '\0' 'X')"
check tr-slow-pipe 'Ea' "$(slow_pipe c3a9610a tr 'é' 'E')"
check tr-again 0 "$(tool_again tr 'a\346\274' 'a' 'A')"
check tr-extend-upper 41425a5a5a0a "$(run_tool tr 'abz1Z\n' '[:lower:]1' '[:upper:]' | hx)"
check tr-extend-upper-space 415a310a "$(run_tool tr 'a 1\n' '[:lower:] ' '[:upper:]' | hx)"
check tr-extend-lower 61627a7a7a0a "$(run_tool tr 'ABZ1z\n' '[:upper:]1' '[:lower:]' | hx)"
check tr-align-fill-upper 'ABZ000' "$(run_tool tr 'abz159\n' '[:digit:][:lower:]' '[0*][:upper:]')"
check tr-align-upper-digit 'abz159' "$(run_tool tr 'ABZ159\n' '[:upper:][:digit:]' 'a-z0-9')"
check tr-align-same-and-pair 41424142c389c3890a "$(run_tool tr 'abAB\303\251\303\211\n' '[:upper:][:lower:]' '[:upper:][:upper:]' | hx)"
check tr-same-class-alpha 'azéÉ漢' "$(run_tool tr 'azéÉ漢\n' '[:alpha:]' '[:alpha:]')"
check tr-same-class-space 61e380806220630a "$(run_tool tr 'a\343\200\200\343\200\200b  c\n' -s '[:space:]' '[:space:]' | hx)"
check tr-same-class-fill 'aéxx' "$(run_tool tr 'aé19\n' '[:alpha:][:digit:]' '[:alpha:][x*]')"
check tr-same-class-shifted 'aéx' "$(run_tool tr 'aé1\n' '1[:alpha:]' 'x[:alpha:]')"
check tr-same-class-later 'AÉ' "$(run_tool tr 'aé\n' '[:lower:][:alpha:][:lower:]' '[:upper:][:alpha:][:upper:]')"
check tr-squeeze-class-mb 'AÉ' "$(run_tool tr 'aa\303\251\303\251\n' -s '[:lower:]' '[:upper:]')"
check tr-repeat-huge-both 'b' "$(run_tool tr 'a\n' '[a*300000000000]' '[b*300000000000]')"
check tr-repeat-huge-first 'z' "$(run_tool tr 'a\n' '[a*300000000000]' 'a-z')"
check tr-repeat-overflow 1 "$(run_tool tr 'a\n' '[a*99999999999999999999999999999]' '[b*1]' >/dev/null 2>&1; echo $?)"
check tr-repeat-eq-3 '===' "$(run_tool tr 'a=b\n' 'a=b' '[=*3]')"
check tr-repeat-eq-fill '===' "$(run_tool tr 'abc\n' 'abc' '[=*]')"
check tr-repeat-eq-zero '===' "$(run_tool tr 'abc\n' 'abc' '[=*0]')"
check tr-repeat-colon-3 ':::' "$(run_tool tr 'a:b\n' 'a:b' '[:*3]')"
check tr-repeat-colon-fill ':::' "$(run_tool tr 'abc\n' 'abc' '[:*]')"
check tr-repeat-colon-zero ':::' "$(run_tool tr 'abc\n' 'abc' '[:*0]')"
check tr-squeeze-set2 'x' "$(run_tool tr 'aabb\n' -s 'ab' 'xx')"
check tr-ds 'bcc' "$(run_tool tr 'aabbcc\n' -ds 'a' 'b')"
check tr-repeat-dec-10 '9X' "$(run_tool tr 'ab\n' '[a*10]b' '0123456789X')"
check tr-repeat-oct-010 '7X' "$(run_tool tr 'ab\n' '[a*010]b' '01234567X')"
check tr-truncate 'XYcd' "$(run_tool tr 'abcd\n' -t 'abcd' 'XY')"

# sort: multibyte -t, character positions in -k, wide -f/-d/-i, buffer growth on -f, and invalid bytes.
check sort-t-mb 'b、1
a、2' "$(run_tool sort 'a、2\nb、1\n' -t、 -k 2,2)"
check sort-t-emoji 'b😀1
a😀2' "$(run_tool sort 'a😀2\nb😀1\n' -t "$(printf '\360\237\230\200')" -k 2,2)"
check sort-t-bad 62ff310a61ff320a "$(run_tool sort 'a\3772\nb\3771\n' -t "$(printf '\377')" -k 2,2 | hx)"
check sort-t-two 2 "$(run_tool sort 'a\n' -t、、 >/dev/null 2>&1; echo $?)"
check sort-t-empty 2 "$(run_tool sort 'a\n' -t '' >/dev/null 2>&1; echo $?)"
check sort-k-char-wide '字a
漢b' "$(run_tool sort '漢b\n字a\n' -k 1.2,1.2)"
check sort-k-char-emoji 'éa
😀b' "$(run_tool sort '\360\237\230\200b\n\303\251a\n' -k 1.2,1.2)"
check sort-k-char-end 'b漢1
a字2' "$(run_tool sort 'a字2\nb漢1\n' -k 1.3,1.3)"
check sort-k-t-char 'x、字a
y、漢b' "$(run_tool sort 'y、漢b\nx、字a\n' -t、 -k 2.2,2.2)"
check sort-f-accent 'é1
É2' "$(run_tool sort '\303\2112\n\303\2511\n' -f)"
check sort-f-grow 'ⱯⱯⱯⱯⱯⱯⱯⱯⱯⱯⱯⱯⱯⱯⱯⱯⱯⱯⱯⱯa
ɐɐɐɐɐɐɐɐɐɐɐɐɐɐɐɐɐɐɐɐb' "$(run_tool sort 'ɐɐɐɐɐɐɐɐɐɐɐɐɐɐɐɐɐɐɐɐb\nⱯⱯⱯⱯⱯⱯⱯⱯⱯⱯⱯⱯⱯⱯⱯⱯⱯⱯⱯⱯa\n' -f)"
check sort-d-mb '、a
b' "$(run_tool sort 'b\n、a\n' -d)"
check sort-d-keep-alnum 'a2
é1' "$(run_tool sort '\303\2511\na2\n' -d)"
check sort-d-bad 610aff620a "$(run_tool sort '\377b\na\n' -d | hx)"
check sort-i-c1 c285610a620a "$(run_tool sort 'b\n\302\205a\n' -i | hx)"
check sort-i-keep-print 'a2
é1' "$(run_tool sort '\303\2511\na2\n' -i)"
check sort-i-bad ff610a620a "$(run_tool sort 'b\n\377a\n' -i | hx)"
check sort-f-keep-bad ff610a "$(run_tool sort '\377a\n\377A\n' -f -u | hx)"

# The C locale has one byte to a character.
# od -c: a character in the field of its first byte, ** in the others, also over the end of a line.
check od-c-accent '   a   é  **  \n' "$(run_tool od 'a\303\251\n' -An -c)"
check od-c-wide '  漢  **  **   b' "$(run_tool od '漢b' -An -c)"
check od-c-four '  😀  **  **  **' "$(run_tool od '\360\237\230\200' -An -c)"
check od-c-line '0000000   0   1   2   3   4   5   6   7   8   9   a   b   c   d   e  漢
0000020  **  **   z
0000023' "$(run_tool od '0123456789abcde漢z' -c)"
check od-c-line-types '0000000   0   1   2   3   4   5   6   7   8   9   a   b   c   d   e  漢
         30  31  32  33  34  35  36  37  38  39  61  62  63  64  65  e6
0000020  **  **   z
         bc  a2  7a
0000023' "$(run_tool od '0123456789abcde漢z' -t c -t x1)"
check od-c-line-bad '0000000   0   1   2   3   4   5   6   7   8   9   a   b   c   d   e 346
0000020 274   z
0000022' "$(run_tool od '0123456789abcde\346\274z' -c)"
check od-c-repeat '0000000  漢  **  **   a  漢  **  **   a  漢  **  **   a  漢  **  **   a
*
0000060' "$(run_tool od '漢a漢a漢a漢a漢a漢a漢a漢a漢a漢a漢a漢a' -c)"
check od-c-bad ' 377 303   x 351' "$(run_tool od '\377\303x\351' -An -c)"
check od-c-unprinted ' 302 205' "$(run_tool od '\302\205' -An -c)"
check od-c-limit '   é  **' "$(run_tool od '\303\251\303\251' -An -c -N2)"
check od-c-limit-cut '   é  ** 303' "$(run_tool od '\303\251\303\251' -An -c -N3)"
check od-c-skip-cut ' 251   x' "$(run_tool od '\303\251x' -An -c -j1)"
check od-c-empty '0000000' "$(run_tool od '' -c)"
check od-x1-plain ' c3 a9' "$(run_tool od '\303\251' -An -t x1)"

export LC_ALL=C
check c-od-c ' 303 251   a' "$(run_tool od '\303\251a' -An -c)"
check c-wc-m 10 "$(w 'あいう\n' -m)"
check c-wc-L 0 "$(w 'あいう\n' -L)"
check c-wc-w 1 "$(w 'あ\343\200\200い' -w)"
check c-cut-c e30a "$(c 'あ\n' -c1 | hx)"
check c-cut-nb 820a "$(c 'あ\n' -nb3 | hx)"
check c-cut-d 1 "$(c 'x\n' -d、 -f1 2>/dev/null; echo $?)"
check c-cut-f 'b,c' "$(c 'a,b,c\n' -d, -f2-)"
check c-fold-wide e6bca20ae5ad97 "$(run_tool fold '漢字' -w 3 | hx)"
check c-expand-wide '漢     x' "$(run_tool expand '漢\tx')"
check c-unexpand-wide e6bca209780a "$(run_tool unexpand '漢     x\n' -a | hx)"
check c-pr-wide e6bca2e5ad20e5ad970a "$(run_tool pr '漢字\n字\n' -t -2 -w 11 | hx)"
check c-fmt-wide c3a9c3a9200ac3a9c3a9200a "$(run_tool fmt '\303\251\303\251 \303\251\303\251\n' -w 4 | hx)"
check c-uniq-s '漢a
字a' "$(run_tool uniq '漢a\n字a\n' -s 1)"
check c-uniq-i 'éa
Éa' "$(run_tool uniq '\303\251a\n\303\211a\n' -i)"
check c-join-t-mb 1 "$(timeout 20 "$BIN/join" -t、 j1 j2 >/dev/null 2>&1; echo $?)"
check c-paste-d-mb 61e36280780a "$(timeout 20 "$BIN/paste" -d '、' p1 p2 p3 | head -n 1 | hx)"
check c-tr-accent 4545610a "$(run_tool tr '\303\251a\n' '\303\251' 'E' | hx)"
check c-tr-upper c380610a "$(run_tool tr '\303\200A\n' '[:upper:]' '[:lower:]' | hx)"
check c-tr-extend-upper 41425a5a5a0a "$(run_tool tr 'abz1Z\n' '[:lower:]1' '[:upper:]' | hx)"
check c-tr-extend-upper-space 415a310a "$(run_tool tr 'a 1\n' '[:lower:] ' '[:upper:]' | hx)"
check c-tr-repeat-eq-3 '===' "$(run_tool tr 'a=b\n' 'a=b' '[=*3]')"
check c-tr-repeat-colon-3 ':::' "$(run_tool tr 'a:b\n' 'a:b' '[:*3]')"
check c-sort-t-mb 2 "$(run_tool sort 'a\n' -t、 >/dev/null 2>&1; echo $?)"
check c-sort-k-byte '字a
漢b' "$(run_tool sort '漢b\n字a\n' -k 1.2,1.2)"
check c-sort-f-accent 'É2
é1' "$(run_tool sort '\303\2112\n\303\2511\n' -f)"

# A sanitizer report on the program's stderr is a failure too (see stderr.log).
check sanitizer-reports 0 "$(grep -E -c 'runtime error|AddressSanitizer' "$WORK/stderr.log")"

if [ "$bad" != 0 ]; then
	echo "text-character-tools-host-test: FAIL ($bad of $all differ)"
	exit 1
fi
echo "text-character-tools-host-test: PASS ($all cases)"
