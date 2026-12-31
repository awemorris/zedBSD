#!/bin/sh
# Builds base commands of the tree for the host and checks that a command whose
# standard output cannot be written says so and does not end with success:
# "COMMAND: standard output: REASON" once on standard error, and the status of
# an error of that command (1; 2 for grep and sort; 3 for expr; 125 for tsort).
# A command that wrote to standard output as it should keeps the same output and
# status, and one that wrote nothing is not faulted.
#
#   sh tests/command-output-host-test.sh [WORKDIR]
#
# /dev/full takes no byte; a pipe whose reader has gone, with SIGPIPE ignored,
# and a closed standard output are tried as well.  The programs are compiled
# with the host's headers, the tree's <regex.h> and tests/host-getprogname.h,
# under AddressSanitizer and UndefinedBehaviorSanitizer (SANITIZE=0 builds
# without them).  TREE names another tree to take the sources from.  The
# standard output and status of each case that succeeds are kept in WORKDIR/out
# (WORKDIR defaults to build/tmp/command-output).  Each failing case is printed;
# the last line is `command-output-host-test: PASS` or a failure.  Exits 2 if
# it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
WORK=${1:-$ROOT/build/tmp/command-output}
CC=${CC:-cc}
SANITIZE=${SANITIZE:-1}
mkdir -p "$WORK/inc" "$WORK/bin" "$WORK/files" "$WORK/out" "$WORK/err" || exit 2
WORK=$(cd "$WORK" && pwd) || exit 2
BIN=$WORK/bin
cp "$TREE/include/libc/regex.h" "$WORK/inc/regex.h" || exit 2

SAN="-g -O1"
if [ "$SANITIZE" != 0 ]; then
	SAN="$SAN -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
fi
INCLUDES="-D_GNU_SOURCE -I$WORK/inc -I$TREE -I$TREE/include -I$TREE/userland/base/common -idirafter $TREE/include/libc"
INCLUDES="$INCLUDES -include $ROOT/tests/host-getprogname.h"
B=$TREE/userland/base
C=$B/common

# The collation entry points that the tree's regcomp calls.
$CC -std=c11 $SAN $INCLUDES -c "$ROOT/tests/text-regex-tools-host-shim.c" -o "$WORK/shim.o" || exit 2
REGEX="$WORK/shim.o"
for source in rx-base rx-set rx-tree rx-parse rx-prog rx-text rx-nfa rx-scan rx-resolve rx-walk rx-memo rx-search rx-chain rx-api rx-error; do
	$CC -std=c11 $SAN $INCLUDES -w -c "$TREE/src/libc/regex/$source.c" -o "$WORK/$source.o" || exit 2
	REGEX="$REGEX $WORK/$source.o"
done

# build NAME SOURCE...: builds one command with the shared command helpers.
build() {
	name=$1
	shift
	$CC -std=c11 $SAN $INCLUDES -w "$@" "$C/command.c" $REGEX -o "$BIN/$name" -lm || exit 2
}

build ar "$B/ar/main.c" "$B/cc/lib/zc_args.c" "$C/archive.c" "$C/archive_index.c" "$C/elf_symbols.c"
build cal "$B/cal/main.c"
build cflow "$B/cflow/main.c" "$C/c_parser.c"
build cxref "$B/cxref/main.c" "$C/c_parser.c"
build echo "$B/echo/main.c" "$B/sh/printf.c" "$C/builtin-standalone.c"
build ed "$B/ed/"*.c "$C/multibyte.c"
build expr "$B/expr/main.c"
build file "$B/file/main.c"
build fmt "$B/fmt/main.c" "$C/multibyte.c"
build grep "$B/grep/main.c" "$B/grep/search.c" "$C/multibyte.c"
build head "$B/head/main.c"
build hostname "$B/hostname/main.c"
build iconv "$B/iconv/main.c"
build infocmp "$B/infocmp/main.c" "$C/terminfo.c"
build join "$B/join/main.c" "$C/multibyte.c"
# The keywords are read with zedBSD's nl_items, which the host's C library does not
# know, so every one of them is given as a period.
printf 'char *host_langinfo(int item) { (void)item; return "."; }\n' >"$WORK/langinfo.c"
build locale "$B/locale/main.c" "$WORK/langinfo.c" -Dnl_langinfo=host_langinfo
build nm "$B/nm/main.c" "$C/archive.c" "$C/elf_symbols.c"
build od "$B/od/main.c"
build paste "$B/paste/main.c" "$C/multibyte.c"
build printf "$B/printf/main.c" "$B/sh/printf.c" "$C/builtin-standalone.c"
build prs "$B/sccs/main.c" "$C/sccs.c"
ln -sf prs "$BIN/admin" || exit 2
build readlink "$B/readlink/main.c"
build realpath "$B/realpath/main.c"
build sed "$B/sed/main.c" "$B/sed/compile.c" "$B/sed/execute.c" "$C/multibyte.c"
build seq "$B/seq/main.c"
build sort "$B/sort/main.c" "$C/multibyte.c"
build tac "$B/tac/main.c"
build tail "$B/tail/main.c"
build tr "$B/tr/main.c" "$C/multibyte.c"
build tsort "$B/tsort/main.c"
build uniq "$B/uniq/main.c" "$C/multibyte.c"
build what "$B/sccs/main.c" "$C/sccs.c"
build whoami "$B/whoami/main.c"

cd "$WORK/files" || exit 2
export ASAN_OPTIONS=detect_leaks=0
export LC_ALL=C
printf 'b\na\nb\n' >t1
printf 'a\na\nb\n' >t2
printf '1\n2\n3\n' >nums
printf '1 a\n2 b\n' >j1
printf '1 x\n2 y\n' >j2
printf 'hello   world\n' >words
printf 'a b b c\n' >pairs
printf 'x @(#)ver 1.0 y\n' >marked
printf 'ab' >ab
printf 'int f(void) { return 0; }\nint main(void) { return f(); }\n' >prog.c
printf 'int nm_function(void) { return 0; }\n' >obj.c
$CC -c obj.c -o obj.o || exit 2
[ -L link ] || ln -s t1 link || exit 2
i=0
: >big
while [ "$i" -lt 2000 ]; do
	printf 'line %s of a file that is longer than one buffer of standard output\n' "$i"
	i=$((i + 1))
done >big
"$BIN/ar" -rc lib.a t1 || exit 2
rm -f s.test
"$BIN/admin" -it1 s.test >/dev/null 2>&1 || exit 2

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

# good NAME STATUS WANT PROGRAM ARG...: a run that writes its output.  WANT is
# the whole output, or =TEXT for a text it only has to hold.
good() {
	name=$1
	status=$2
	want=$3
	shift 3
	program=$1
	shift
	timeout 20 "$BIN/$program" "$@" >"$WORK/out/$name" 2>"$WORK/err/$name" </dev/null
	got=$?
	echo "$got" >"$WORK/out/$name.status"
	check "$name-status" "$status" "$got"
	case $want in
	=*)
		if ! grep -F -q -e "${want#=}" "$WORK/out/$name"; then
			check "$name-output" "a line with ${want#=}" "$(head -n 3 "$WORK/out/$name")"
		else
			check "$name-output" found found
		fi
		;;
	*)
		check "$name-output" "$want" "$(cat "$WORK/out/$name")"
		;;
	esac
	check "$name-silent" "" "$(cat "$WORK/err/$name")"
}

# told NAME PROGRAM: the standard error of the case names the failed output
# once, and says nothing else.
told() {
	check "$1-message" 1 "$(grep -c "^$2: standard output: ." "$WORK/err/$1")"
	check "$1-message-only" 1 "$(wc -l <"$WORK/err/$1" | tr -d ' ')"
}

# full NAME STATUS PROGRAM ARG...: the same run with no room for its output.
full() {
	name=$1
	status=$2
	shift 2
	program=$1
	shift
	timeout 20 "$BIN/$program" "$@" >/dev/full 2>"$WORK/err/$name.full" </dev/null
	got=$?
	check "$name-full-status" "$status" "$got"
	told "$name.full" "$program"
}

# both NAME STATUS FULL_STATUS WANT PROGRAM ARG...: a good and a full run.
both() {
	name=$1
	status=$2
	full_status=$3
	want=$4
	shift 4
	good "$name" "$status" "$want" "$@"
	full "$name" "$full_status" "$@"
}

both ar 0 1 "t1" ar -t lib.a
both ar-verbose 0 1 "=t1" ar -tv lib.a
both ar-version 0 1 "=ar 1" ar -V lib.a
both cal 0 1 "=December 2026" cal 12 2026
both cflow 0 1 "=main" cflow prog.c
both cxref 0 1 "=main" cxref prog.c
both echo 0 1 "hi there" echo hi there
both echo-plain 0 1 'a\n' echo -E 'a\n'
both expr 0 3 "2" expr 1 + 1
both expr-zero 1 3 "0" expr 1 - 1
both file 0 1 "t1: text" file t1
both fmt 0 1 "=hello world" fmt words
both grep 0 2 "a" grep a t1
both grep-count 0 2 "2" grep -c b t1
both grep-version 0 2 "=grep (" grep --version
both grep-help 0 2 "=usage: grep" grep --help
both head 0 1 "b" head -n 1 t1
both head-version 0 1 "=head (" head --version
both hostname 0 1 "$(uname -n)" hostname
both iconv 0 1 "$(cat t1)" iconv t1
both infocmp 0 1 "=vt100" infocmp -A "$TREE/userland/base/terminfo" vt100
both join 0 1 "1 a x
2 b y" join j1 j2
both locale 0 1 "=LC_ALL=C" locale
both locale-list 0 1 "=POSIX" locale -a
both locale-charmaps 0 1 "US-ASCII
UTF-8" locale -m
both locale-category 0 1 "=." locale LC_NUMERIC
both locale-keyword 0 1 "=." locale decimal_point
both nm 0 1 "=T nm_function" nm obj.o
both od 0 1 "=0000002" od -c ab
both paste 0 1 "$(printf 'b\t1\na\t2\nb\t3')" paste t1 nums
both paste-serial 0 1 "$(printf '1\t2\t3')" paste -s nums
both printf 0 1 "hi" printf '%s\n' hi
both prs 0 1 "=1.1" prs s.test
both readlink 0 1 "t1" readlink link
both readlink-version 0 1 "=readlink (" readlink --version
both realpath 0 1 "$(pwd -P)/t1" realpath t1
both sed 0 1 "b
z
b" sed 's/a/z/' t1
both sed-version 0 1 "=sed (" sed --version
both sed-help 0 1 "=usage: sed" sed --help
both seq 0 1 "1
2
3" seq 3
both sort 0 2 "a
b
b" sort t1
both sort-version 0 2 "=sort (" sort --version
both tac 0 1 "3
2
1" tac nums
both tail 0 1 "b" tail -n 1 t1
both tail-version 0 1 "=tail (" tail --version
both tr-version 0 1 "=tr (" tr --version
both tsort 0 125 "a
b
c" tsort pairs
both uniq 0 1 "a
b" uniq t2
both uniq-version 0 1 "=uniq (" uniq --version
both what 0 1 "$(printf 'marked:\n\tver 1.0 y')" what marked
both whoami 0 1 "$(id -un)" whoami

# tr reads only its standard input.
check tr-output "B
A
B" "$(timeout 20 "$BIN/tr" a-z A-Z <t1)"
timeout 20 "$BIN/tr" a-z A-Z <t1 >/dev/full 2>"$WORK/err/tr.full"
check tr-full-status 1 "$?"
told tr.full tr

# ed reads commands from standard input and prints lines to standard output.
printf '1,$p\nq\n' | timeout 20 "$BIN/ed" -s t1 >"$WORK/out/ed" 2>"$WORK/err/ed"
check ed-status 0 "$?"
check ed-output "$(cat t1)" "$(cat "$WORK/out/ed")"
check ed-silent "" "$(cat "$WORK/err/ed")"
printf '1,$p\nq\n' | timeout 20 "$BIN/ed" -s t1 >/dev/full 2>"$WORK/err/ed.full"
check ed-full-status 1 "$?"
told ed.full ed

# Named output files: writing to /dev/full must fail and name the file.
# told_file NAME PROGRAM FILE
told_file() {
	check "$1-message" 1 "$(grep -c "^$2: $3: ." "$WORK/err/$1")"
	check "$1-message-only" 1 "$(wc -l <"$WORK/err/$1" | tr -d ' ')"
}

timeout 20 "$BIN/uniq" t2 /dev/full >/dev/null 2>"$WORK/err/uniq-named.full" </dev/null
check uniq-named-full-status 1 "$?"
told_file uniq-named.full uniq /dev/full

timeout 20 "$BIN/sort" -o /dev/full t1 >/dev/null 2>"$WORK/err/sort-named.full" </dev/null
check sort-named-full-status 2 "$?"
told_file sort-named.full sort /dev/full

timeout 20 "$BIN/cxref" -o /dev/full prog.c >/dev/null 2>"$WORK/err/cxref-named.full" </dev/null
check cxref-named-full-status 1 "$?"
told_file cxref-named.full cxref /dev/full

timeout 20 "$BIN/sed" -n 'w /dev/full' t1 >/dev/null 2>"$WORK/err/sed-w.full" </dev/null
check sed-w-full-status 1 "$?"
told_file sed-w.full sed /dev/full

timeout 20 "$BIN/sed" -n 's/a/z/w /dev/full' t1 >/dev/null 2>"$WORK/err/sed-sw.full" </dev/null
check sed-sw-full-status 1 "$?"
told_file sed-sw.full sed /dev/full

# sed w: one failing file does not stop other files or stdout; /dev/stdout and /dev/stderr are not double-closed.
rm -f sed-ok.out
timeout 20 "$BIN/sed" -e 'w /dev/full' -e 'w sed-ok.out' -e 'w /dev/stdout' t1 >"$WORK/out/sed-multi" 2>"$WORK/err/sed-multi.full" </dev/null
check sed-multi-status 1 "$?"
told_file sed-multi.full sed /dev/full
check sed-multi-ok "$(cat t1)" "$(cat sed-ok.out)"
check sed-multi-stdout "$(printf 'b\nb\na\na\nb\nb')" "$(cat "$WORK/out/sed-multi")"

# sed w: an existing higher quit status is not lowered by a write failure.
timeout 20 "$BIN/sed" -n -e 'w /dev/full' -e 'q5' t1 >/dev/null 2>"$WORK/err/sed-w-quit.full" </dev/null
check sed-w-quit-status 5 "$?"
told_file sed-w-quit.full sed /dev/full

# Named output files: normal runs match expected contents and stay silent.
rm -f uniq-ok.out sort-ok.out cxref-ok.out sed-good.out
timeout 20 "$BIN/uniq" t2 uniq-ok.out >/dev/null 2>"$WORK/err/uniq-ok" </dev/null
check uniq-ok-status 0 "$?"
check uniq-ok-output "a
b" "$(cat uniq-ok.out)"
check uniq-ok-silent "" "$(cat "$WORK/err/uniq-ok")"

timeout 20 "$BIN/sort" -o sort-ok.out t1 >/dev/null 2>"$WORK/err/sort-ok" </dev/null
check sort-ok-status 0 "$?"
check sort-ok-output "a
b
b" "$(cat sort-ok.out)"
check sort-ok-silent "" "$(cat "$WORK/err/sort-ok")"

timeout 20 "$BIN/cxref" -o cxref-ok.out prog.c >/dev/null 2>"$WORK/err/cxref-ok" </dev/null
check cxref-ok-status 0 "$?"
check cxref-ok-output found "$(grep -F -q -e main cxref-ok.out && echo found)"
check cxref-ok-silent "" "$(cat "$WORK/err/cxref-ok")"

timeout 20 "$BIN/sed" -n 'w sed-good.out' t1 >/dev/null 2>"$WORK/err/sed-good" </dev/null
check sed-good-status 0 "$?"
check sed-good-output "$(cat t1)" "$(cat sed-good.out)"
check sed-good-silent "" "$(cat "$WORK/err/sed-good")"

# Mid-write failure (file size limit hit after partial write) for sort, sed, and uniq.
(
	ulimit -f 1
	env --ignore-signal=XFSZ timeout 20 "$BIN/uniq" big uniq-mid.out >/dev/null 2>"$WORK/err/uniq-mid" </dev/null
	echo "$?" >"$WORK/err/uniq-mid.status"
)
check uniq-mid-status 1 "$(cat "$WORK/err/uniq-mid.status")"
told_file uniq-mid uniq uniq-mid.out

(
	ulimit -f 1
	env --ignore-signal=XFSZ timeout 20 "$BIN/sort" -o sort-mid.out big >/dev/null 2>"$WORK/err/sort-mid" </dev/null
	echo "$?" >"$WORK/err/sort-mid.status"
)
check sort-mid-status 2 "$(cat "$WORK/err/sort-mid.status")"
told_file sort-mid sort sort-mid.out

(
	ulimit -f 1
	env --ignore-signal=XFSZ timeout 20 "$BIN/sed" -n 'w sed-mid.out' big >/dev/null 2>"$WORK/err/sed-mid" </dev/null
	echo "$?" >"$WORK/err/sed-mid.status"
)
check sed-mid-status 1 "$(cat "$WORK/err/sed-mid.status")"
told_file sed-mid sed sed-mid.out

# tail -f exits with status 1 when standard output cannot be written.
timeout 5 "$BIN/tail" -f t1 >/dev/full 2>"$WORK/err/tail-f.full" </dev/null
check tail-f-full-status 1 "$?"
told tail-f.full tail

# Output longer than the buffer fails before the last flush.
for program in head tail; do
	full "$program-long" 1 "$program" -n 2000 big
done
full sed-long 1 sed p big
full grep-long 2 grep line big
full sort-long 2 sort big
full paste-long 1 paste big
full seq-long 1 seq 5000

# A command that already failed keeps its own status.
timeout 20 "$BIN/sed" q5 t1 >/dev/full 2>"$WORK/err/sed-quit.full"
check sed-quit-status 5 "$?"
told sed-quit.full sed
timeout 20 "$BIN/head" -n 1 missing t1 >/dev/full 2>"$WORK/err/head-missing.full"
check head-missing-status 1 "$?"
check head-missing-message 1 "$(grep -c '^head: standard output: .' "$WORK/err/head-missing.full")"
timeout 20 "$BIN/grep" a missing t1 >/dev/full 2>"$WORK/err/grep-missing.full"
check grep-missing-status 2 "$?"
check grep-missing-message 1 "$(grep -c '^grep: standard output: .' "$WORK/err/grep-missing.full")"

# A command that writes nothing to standard output has nothing to fail at.
# quiet NAME STATUS PROGRAM ARG...
quiet() {
	name=$1
	status=$2
	shift 2
	program=$1
	shift
	timeout 20 "$BIN/$program" "$@" >/dev/full 2>"$WORK/err/$name" </dev/null
	check "$name-status" "$status" "$?"
	check "$name-message" 0 "$(grep -c 'standard output' "$WORK/err/$name")"
}
quiet grep-none 1 grep z t1
quiet grep-quiet 0 grep -q a t1
quiet sort-check 1 sort -c t1
quiet uniq-file 0 uniq t2 uniq.out
quiet seq-none 0 seq 3 1
quiet readlink-none 1 readlink t1

# A closed standard output.
timeout 20 "$BIN/echo" hi >&- 2>"$WORK/err/echo-closed"
check echo-closed-status 1 "$?"
told echo-closed echo
timeout 20 "$BIN/grep" z t1 >&- 2>"$WORK/err/grep-closed"
check grep-closed-status 1 "$?"

# A reader that has gone: an error when SIGPIPE is ignored, and as before the
# signal when it is not.
# pipe NAME SIGNAL_OPTION PROGRAM ARG...: the status is left in $WORK/err/NAME.status.
pipe() {
	name=$1
	signal=$2
	shift 2
	program=$1
	shift
	{
		env "$signal=PIPE" timeout 20 "$BIN/$program" "$@" 2>"$WORK/err/$name"
		echo "$?" >"$WORK/err/$name.status"
	} | head -c 1 >/dev/null
}
pipe seq-epipe --ignore-signal seq 100000
check seq-epipe-status 1 "$(cat "$WORK/err/seq-epipe.status")"
told seq-epipe seq
pipe sed-epipe --ignore-signal sed p big
check sed-epipe-status 1 "$(cat "$WORK/err/sed-epipe.status")"
told sed-epipe sed
pipe seq-sigpipe --default-signal seq 100000
check seq-sigpipe-status 141 "$(cat "$WORK/err/seq-sigpipe.status")"
check seq-sigpipe-silent "" "$(cat "$WORK/err/seq-sigpipe")"
pipe tail-f-sigpipe --default-signal tail -f -n 2000 big
check tail-f-sigpipe-status 141 "$(cat "$WORK/err/tail-f-sigpipe.status")"
check tail-f-sigpipe-silent "" "$(cat "$WORK/err/tail-f-sigpipe")"

# A sanitizer report on any program's standard error is a failure too.
check sanitizer-reports 0 "$(cat "$WORK"/err/* | grep -E -c 'runtime error|AddressSanitizer')"

if [ "$bad" != 0 ]; then
	echo "command-output-host-test: FAIL ($bad of $all differ)"
	exit 1
fi
echo "command-output-host-test: PASS ($all cases)"
