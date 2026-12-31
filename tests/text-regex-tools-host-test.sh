#!/bin/sh
# Builds sed, awk, grep, ed and pax of the tree for the host, over the tree's
# regcomp and regexec, and compares what they write with expected values worked
# out by hand from POSIX, and from gawk's documented extensions.
#
#   sh tests/text-regex-tools-host-test.sh [WORKDIR]
#
# The programs are compiled with the host's headers, but with the tree's
# <regex.h> and with mbrtowc and mbtowc decoding as the zedBSD C library does
# (tests/text-regex-tools-host-shim.c).  They run under AddressSanitizer and
# UndefinedBehaviorSanitizer; SANITIZE=0 builds without them.  REGEX_SOURCES
# names other regcomp and regexec sources (paths from the top of the tree) to
# test with, and ED_SOURCE another main.c of ed.  A second ed, built with
# tests/text-regex-tools-host-ed.c, gets signals and failures at chosen places.
# tests/text-regex-tools-host-tty.py types at an ed on a pseudo terminal.
# The cases that name /dev files are not run by root.  Each differing case is
# printed; the last line is `text-regex-tools-host-test: PASS` or a failure.
# Exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/text-regex-tools}
CC=${CC:-cc}
SANITIZE=${SANITIZE:-1}
mkdir -p "$WORK/inc" "$WORK/bin" "$WORK/files/d/d" || exit 2
WORK=$(cd "$WORK" && pwd) || exit 2
BIN=$WORK/bin
cp "$ROOT/include/libc/regex.h" "$WORK/inc/regex.h" || exit 2

SAN="-g -O1"
if [ "$SANITIZE" != 0 ]; then
	SAN="$SAN -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
fi
INCLUDES="-D_GNU_SOURCE -I$WORK/inc -I$ROOT -I$ROOT/include -idirafter $ROOT/include/libc -include $ROOT/tests/host-getprogname.h"
RENAME="-Dmbrtowc=zed_mbrtowc -Dmbtowc=zed_mbtowc"
REGEX_SOURCES=${REGEX_SOURCES:-src/libc/regex/rx-base.c src/libc/regex/rx-set.c src/libc/regex/rx-tree.c src/libc/regex/rx-parse.c src/libc/regex/rx-prog.c src/libc/regex/rx-text.c src/libc/regex/rx-nfa.c src/libc/regex/rx-scan.c src/libc/regex/rx-resolve.c src/libc/regex/rx-walk.c src/libc/regex/rx-memo.c src/libc/regex/rx-search.c src/libc/regex/rx-chain.c src/libc/regex/rx-api.c src/libc/regex/rx-error.c}
REGEX=
for source in $REGEX_SOURCES; do
	REGEX="$REGEX $ROOT/$source"
done

$CC $SAN $INCLUDES -c "$ROOT/tests/text-regex-tools-host-shim.c" -o "$WORK/shim.o" || exit 2
for program in sed awk grep; do
	$CC -std=c11 $SAN $INCLUDES $RENAME "$ROOT"/userland/base/$program/*.c "$ROOT/userland/base/common/command.c" "$ROOT/userland/base/common/multibyte.c" $REGEX "$WORK/shim.o" -o "$BIN/$program" -lm || exit 2
done
ED_SOURCE=${ED_SOURCE:-$ROOT/userland/base/ed/main.c}
ED_OTHERS="$ROOT/userland/base/ed/buffer.c $ROOT/userland/base/ed/address.c $ROOT/userland/base/ed/substitute.c $ROOT/userland/base/ed/file.c $ROOT/userland/base/ed/global.c $ROOT/userland/base/common/command.c $ROOT/userland/base/common/multibyte.c"
$CC -std=c11 $SAN $INCLUDES $RENAME "$ED_SOURCE" $ED_OTHERS $REGEX "$WORK/shim.o" -o "$BIN/ed" -lm || exit 2
# The ed whose calls in main.c and file.c are the test's (see text-regex-tools-host-ed.c).
STAND_IN="-Dopen=ed_test_open -Dlseek=ed_test_lseek -Dfcntl=ed_test_fcntl -Dfstat=ed_test_fstat"
STAND_IN="$STAND_IN -Dftruncate=ed_test_ftruncate -Dfsync=ed_test_fsync -Dclose=ed_test_close -Dferror=ed_test_ferror"
STAND_IN="$STAND_IN -Ded_buffer_insert=ed_test_buffer_insert"
$CC -std=c11 $SAN $INCLUDES $RENAME $STAND_IN -c "$ED_SOURCE" -o "$WORK/ed-main.o" || exit 2
$CC -std=c11 $SAN $INCLUDES $RENAME $STAND_IN -c "$ROOT/userland/base/ed/file.c" -o "$WORK/ed-file.o" || exit 2
$CC -std=c11 $SAN -D_GNU_SOURCE -c "$ROOT/tests/text-regex-tools-host-ed.c" -o "$WORK/ed-stand-in.o" || exit 2
ED_TEST_OTHERS="$ROOT/userland/base/ed/buffer.c $ROOT/userland/base/ed/address.c $ROOT/userland/base/ed/substitute.c $ROOT/userland/base/ed/global.c $ROOT/userland/base/common/command.c $ROOT/userland/base/common/multibyte.c"
$CC -std=c11 $SAN $INCLUDES $RENAME "$WORK/ed-main.o" "$WORK/ed-file.o" "$WORK/ed-stand-in.o" $ED_TEST_OTHERS $REGEX "$WORK/shim.o" -o "$BIN/ed-test" -lm || exit 2
$CC -std=c17 $SAN $INCLUDES $RENAME "$ROOT"/userland/base/pax/*.c "$ROOT/userland/base/common/multibyte.c" $REGEX "$WORK/shim.o" -o "$BIN/pax" || exit 2
# AWK_DIR names another directory with awk's .c files, as the mutation check of awk does.
if [ -n "${AWK_DIR:-}" ]; then
	$CC -std=c11 $SAN $INCLUDES $RENAME "$AWK_DIR"/*.c "$ROOT/userland/base/common/command.c" "$ROOT/userland/base/common/multibyte.c" $REGEX "$WORK/shim.o" -o "$BIN/awk" -lm || exit 2
fi

cd "$WORK/files" || exit 2
export ASAN_OPTIONS=detect_leaks=0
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

# hex: writes the bytes it reads in hexadecimal, so that any byte can be compared.
hex() {
	od -An -tx1 | tr -d ' \n'
}

# run PROGRAM ARG...: runs a built program, with a time limit.
run() {
	program=$1
	shift
	timeout 20 "$BIN/$program" "$@"
}

# run_at PLACE SIGNAL ARG...: runs the ed with the test's calls, acting at PLACE.
run_at() {
	(
		ED_TEST_PLACE=$1
		ED_TEST_SIGNAL=$2
		export ED_TEST_PLACE ED_TEST_SIGNAL
		shift 2
		run ed-test "$@"
	)
}

export LC_ALL=C.UTF-8
exec 2>"$WORK/stderr.log"

# The first line of a file is found before any byte was read into the buffer.
printf 'a\nb\n' >f1
check grep-first a "$(run grep a f1)"
check grep-stdin x "$(printf 'x\n' | run grep x)"

# gawk: in a regex RS, ^ matches only at the start of a file or stream.
records='{printf "[%s|%s]",$0,RT}'
printf 'ab a' >f2
check rs-start '[|a][ab a|]' "$(printf 'aab a' | run awk -v RS='^a' "$records")"
check rs-start-or-comma '[|a][ab a|]' "$(printf 'aab a' | run awk -v RS='(^|,)a' "$records")"
check rs-each-file '[|a][b a|][|a][b a|]' "$(run awk -v RS='^a|,,' "$records" f2 f2)"
check rs-changed '[x|,][ab a|]' "$(printf 'x,ab a' | run awk -v RS=, 'NR==1{RS="^a|;;"}{printf "[%s|%s]",$0,RT}')"
check rs-getline '[|a][b a|]' "$(run awk 'BEGIN{RS="^a|;;"; while ((getline l < "f2") > 0) printf "[%s|%s]",l,RT}')"
check rs-reopened '[|a][b a|][|a][b a|]' "$(run awk 'BEGIN{RS="^a|;;"; for (i = 0; i < 2; i++) { while ((getline l < "f2") > 0) printf "[%s|%s]",l,RT; close("f2") } }')"
check rs-word-start '[|a][|a][|b][ |a]' "$(printf 'aab a' | run awk -v RS='\\<.' "$records")"

# A match of a regex RS is taken only where characters end, and every byte
# read past it is read again.
check rs-mb-class '[x|,、][y|,][z|]' "$(printf 'x,、y,z' | run awk -v RS='[,、]+' "$records")"
check rs-mb-alternative '[|aé][b|]' "$(printf 'aéb' | run awk -v RS='a|aé' "$records")"
check rs-mb-space '[x| 　][y| ][z|]' "$(printf 'x 　y z' | run awk -v RS='[[:space:]]+' "$records")"
check rs-mb-optional '[x|,漢][y|,z]' "$(printf 'x,漢y,z' | run awk -v RS=',.?' "$records")"
check rs-mb-not-separator '[x|,][、y|,][z|]' "$(printf 'x,、y,z' | run awk -v RS='[,;]+' "$records")"
check rs-partial-end '[x|,][?|]' "$(printf 'x,\343' | run awk -v RS='[,;]+' "$records" | LC_ALL=C tr '\343' '?')"
check rs-partial-bad '[x|,][?y|]' "$(printf 'x,\343y' | run awk -v RS='[,;]+' "$records" | LC_ALL=C tr '\343' '?')"
printf 'x,、y,z' >f3
check rs-mb-getline '[x|,、][y|,][z|]' "$(run awk 'BEGIN{RS="[,、]+"; while ((getline l < "f3") > 0) printf "[%s|%s]",l,RT}')"
check rs-back-then-one '[a|,][b|;][c|]' "$(printf 'a,b;c' | run awk -v RS=',|;;' 'NR==1{RS=";"}{printf "[%s|%s]",$0,RT}')"

# The bytes given back to standard input are seen by getline < "-" too.
mixed='NR==1{printf "[%s]",$0; getline x < "-"; printf "{%s}",x} NR>1{printf "[%s]",$0}'
check rs-mixed '[a]{b}[c][d]' "$(printf 'a,b,c,d' | run awk -v RS=',+' "$mixed")"
check rs-mixed-getline-first '{a}[b][c]' "$(printf 'a,b,c' | run awk -v RS=',+' 'BEGIN{getline x < "/dev/stdin"; printf "{%s}",x} {printf "[%s]",$0}')"

# A longer candidate that ends at a word edge gives back many bytes at once.
printf 'xaaaab' >f4
check rs-long-back '[x|a][|a][|a][|a][b|]' "$(run awk -v RS='xa*\\>|a' "$records" f4)"
check rs-long-count 41:42 "$(printf 'x%040db' 0 | tr 0 a | run awk -v RS='xa*\\>|a' '{c+=length($0)+length(RT)} END{print NR ":" c}')"
check rs-long-reopened '[x|a][|a][|a][|a][b|]' "$(run awk 'BEGIN{RS="xa*\\>|a"; getline l < "f4"; close("f4"); while ((getline l < "f4") > 0) printf "[%s|%s]",l,RT}')"
check rs-long-nextfile '[x|a][x|a]' "$(run awk -v RS='xa*\\>|a' '{printf "[%s|%s]",$0,RT; nextfile}' f4 f4)"

# A whole character, or a byte that begins none, waits for no more input.
check rs-no-wait a "$( (printf 'a,b'; sleep 3) | timeout 2 "$BIN/awk" -v RS=',+' 'NR==1{print; exit}')"
check rs-no-wait-multibyte a "$( (printf 'a,é'; sleep 3) | timeout 2 "$BIN/awk" -v RS=',+' 'NR==1{print; exit}')"
check rs-no-wait-bad-byte a "$( (printf 'a,\377'; sleep 3) | timeout 2 "$BIN/awk" -v RS=',+' 'NR==1{print; exit}')"

# The longest match of what is read so far ends a record, as gawk has it.
check rs-longest-of-read "$(printf '[|b][|a;;b\nb][xx|]')" "$(printf 'ba;;b\nbxx' | run awk -v RS='a[^a]*b|b' "$records")"

# Once standard input has been read by getline, the main input is not at its start.
check rs-start-after-getline '{xx}[aa3|]' "$(printf 'xx;;aa3' | run awk -v RS='^a|;;' 'BEGIN{getline l < "-"; printf "{%s}",l} {printf "[%s|%s]",$0,RT}')"

# A record is read in blocks, so a long one takes time in proportion to it.
check rs-long-record 2:400001 "$({ head -c 400000 /dev/zero | tr '\0' a; printf ',b'; } | timeout 10 "$BIN/awk" -v RS='[,;]+' '{n+=length($0)} END{print NR ":" n}')"

# What is read of a pipe is used at once, and a match that reaches its end waits.
check rs-long-record-pipe 2:16000001 "$({ head -c 16000000 /dev/zero | tr '\0' a; printf ',b'; } | timeout 10 "$BIN/awk" -v RS='[,;]+' '{n+=length($0)} END{print NR ":" n}')"
check rs-long-pipe-now 3000000 "$( (head -c 3000000 /dev/zero | tr '\0' a; printf ',b'; sleep 5) | timeout 4 "$BIN/awk" -v RS=',+' '{print length($0); fflush()}')"
check rs-pipe-now a "$( (printf 'a,b'; sleep 2; printf ',c') | timeout 1 "$BIN/awk" -v RS=',+' '{print; fflush()}')"
check rs-pipe-may-grow '' "$( (printf 'a,'; sleep 2) | timeout 1 "$BIN/awk" -v RS=',+' '{print; fflush()}')"
check rs-split-character '[x|éé][y|]' "$( (printf 'x\303'; sleep 1; printf '\251\303\251y') | run awk -v RS='é+' "$records")"

# RS changes between a regex, paragraphs and a regex, and nothing read is lost.
check rs-paragraph-between "$(printf '[a|;;][b|\n\n][c|;;][d|]')" "$(printf 'a;;b\n\n\nc;;d' | run awk -v RS=';;' 'NR==1{RS=""} NR==2{RS=";+"} {printf "[%s|%s]",$0,RT}')"

# A file that cannot be read is reported, and getline from it gives -1.
for separator in ',+' ',' ''; do
	check "rs-read-error [$separator]" "$(printf 'awk: error reading d: Is a directory\n2')" "$(run awk -v RS="$separator" '{print}' d 2>&1; echo $?)"
	check "rs-read-error-stdin [$separator]" "$(printf 'awk: error reading standard input: Is a directory\n2')" "$(run awk -v RS="$separator" '{print}' <d 2>&1; echo $?)"
	check "rs-read-error-getline [$separator]" -1 "$(run awk -v RS="$separator" 'BEGIN{print (getline line < "d")}')"
done

# A program read from standard input leaves nothing there to read.
check rs-program-from-stdin 0 "$(printf 'END{print NR}' | run awk -v RS=',+' -f -)"

# awk takes gawk's \y, the edge of a word, outside brackets only.
check y-each-edge 'XabX XyyX XcdX' "$(echo 'ab yy cd' | run awk '{gsub(/\y/,"X");print}')"
check y-before-word 'ab yy Xd' "$(echo 'ab yy cd' | run awk '{gsub(/\yc/,"X");print}')"
check y-in-string 'XabX' "$(echo 'ab' | run awk '{gsub("\\y","X");print}')"
check y-escaped-backslash 'abX' "$(printf 'ab\\y\n' | run awk '{gsub(/\\y/,"X");print}')"
check y-in-brackets 'aX' "$(echo 'ay' | run awk '{gsub(/[y]/,"X");print}')"
check y-after-bracket 'aX' "$(echo 'a]y' | run awk '{gsub(/[]]\yy/,"X");print}')"
check y-not-edge 'Xb' "$(echo 'ayb' | run awk '{gsub(/[[:alpha:]]\By*\B/,"X");print}')"
check y-backslash-in-brackets 'aX' "$(echo 'ay' | run awk '{gsub(/[]\\y]/,"X");print}')"

# After an empty match the next one is a whole character further on.
check awk-gsub-empty 'X漢XéX' "$(echo '漢é' | run awk '{gsub(/x*/,"X");print}')"
check awk-gensub-second '漢Xé' "$(echo '漢é' | run awk '{print gensub(/x*/,"X",2)}')"
check awk-split-empty '2:漢|' "$(echo '漢x' | run awk '{n=split($0,p,/y*|x/); printf "%d:%s|%s", n, p[1], p[2]}')"

# pax -s: ^ matches only at the start of a name, and g replaces every match as ed does.
: >aaab
: >d/d/f
: >漢é
px() {
	run pax -w -s "$1" "$2" | run pax
}
x32=xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx
check pax-start Xaab "$(px ',^a,X,g' aaab)"
check pax-start-dir Xd/f "$(px ',^d/,X,g' d/d/f)"
check pax-empty-matches XaXaXaX "$(px ',b*,X,g' aaab)"
check pax-multibyte X漢XéX "$(px ',x*,X,g' 漢é)"
check pax-once Xaaab "$(px ',b*,X,' aaab)"
check pax-group 'aaa[b]' "$(px ',\(b\),[\1],g' aaab)"
check pax-word Xaaab "$(px ',\<,X,g' aaab)"
check pax-no-match aaab "$(px ',zz,X,g' aaab)"
check pax-grows "$x32$x32${x32}b" "$(px ",a,$x32,g" aaab)"

# A byte that begins no character matches nothing, and hides nothing after it.
printf 'caf\351 foo b\n' >l1
check awk-bad-byte hit "$(run awk '/foo/{print "hit"}' l1)"
check awk-bad-byte-gsub 'XcXaXfX?X' "$(printf 'caf\351\n' | run awk '{gsub(/x*/,"X");print}' | LC_ALL=C tr '\351' '?')"

# sed, grep and ed step through characters of the locale too.
check sed-empty-first-line x "$(printf '\n' | run sed 's/^$/x/')"
check sed-empty-matches 'X漢XéX' "$(echo '漢é' | run sed 's/x*/X/g')"
check ed-empty-matches 'X漢XéX' "$(printf 'a\n漢é\n.\ns/x*/X/g\np\nQ\n' | run ed -s)"

# ed reports the bytes it read or wrote, not the characters, unless -s or - is given.
printf 'ab\n漢é\n' >e1
printf 'ab\ncd' >e2
: >e3
check ed-count-start 9 "$(echo q | run ed e1)"
check ed-count-start-s '' "$(echo q | run ed -s e1)"
check ed-count-start-dash '' "$(echo q | run ed - e1)"
check ed-count-start-prompt '9
*' "$(echo q | run ed -p '*' e1)"
check ed-count-no-newline '5
6' "$(printf 'w e4\nq\n' | run ed e2)"
check ed-count-written 6 "$(wc -c <e4 | tr -d ' ')"
check ed-count-empty 0 "$(echo q | run ed e3)"
check ed-count-read '5
9
15' "$(printf 'r e1\nw e4\nq\n' | run ed e2)"
check ed-count-read-s '' "$(printf 'r e1\nw e4\n1w e5\nq\n' | run ed -s e2)"
check ed-count-range '9
3
6
9' "$(printf '1w e4\n2w e4\n1,2w e4\nq\n' | run ed e1)"
check ed-count-default-name '9
9
9
e1' "$(printf 'w\nw\nf\nq\n' | run ed e1)"
check ed-count-given-name '9
9
9
e1' "$(printf 'w e4\nw\nf\nq\n' | run ed e1)"
check ed-count-failed '9
?
?
?' "$(printf 'r no/file\nw no/file\nr .\nQ\n' | run ed e1)"
check ed-count-no-file '' "$(echo q | run ed no-file)"

# A command in the place of the file runs through the shell, and no file of that name is made.
check ed-shell-command '9
ab
漢é
9
ab
3
0
ab
漢é' "$(printf 'w !cat\n1w !cat\nr !cat </dev/null\n1,2p\nq\n' | run ed e1)"
check ed-shell-command-file '' "$(ls | grep '^!cat')"
echo x >'!note'
check ed-shell-command-read '9
0
2
11' "$(printf 'r !true\nr ./!note\nw e4\nq\n' | run ed e1)"

# w writes into the file itself: its mode and its links stay, a link is followed.
# w1 starts longer than what is written, and is written twice.
# The links are made again in every run, so that nothing of an earlier one is left.
seq 100 >w1
chmod 640 w1
ln -f w1 w2
ln -sf w1 w3
check ed-write-in-place '9
9
9' "$(printf 'w w1\nw w3\nq\n' | run ed e1)"
check ed-write-mode -rw-r----- "$(ls -l w1 | cut -c1-10)"
check ed-write-hard-link "$(cat e1)" "$(cat w2)"
check ed-write-one-file "$(ls -i w1 | cut -d' ' -f1)" "$(ls -i w2 | cut -d' ' -f1)"
check ed-write-symlink l "$(ls -l w3 | cut -c1)"
check ed-write-contents "$(cat e1)" "$(cat w1)"

# A new file has the mode the umask allows; each run needs a name of its own.
check ed-write-new '9
9' "$(umask 027; printf 'w new.%s\nq\n' $$ | run ed e1)"
check ed-write-new-mode -rw-r----- "$(ls -l new.$$ | cut -c1-10)"

# A file that may not be written stays as it is.  Root may write any file.
if [ "$(id -u)" != 0 ]; then
	[ ! -e w4 ] || chmod 644 w4
	echo old >w4
	chmod 444 w4
	check ed-write-refused '9
?
9' "$(printf 'w w4\nw w1\nq\n' | run ed e1)"
	check ed-write-refused-file old "$(cat w4)"
fi

# After a write that fails the buffer is kept and still counts as changed, also
# when it was unchanged before.  Root could replace a device, so is left out.
if [ "$(id -u)" != 0 ] && [ -c /dev/full ]; then
	check ed-write-failed '9
?
?
6
6
e1' "$(printf '1d\nw /dev/full\nq\nw e5\nw e6\nf\nq\n' | run ed e1)"
	check ed-write-after-failure 漢é "$(cat e6)"
	check ed-write-failed-unchanged '9
?
?
2' "$(printf 'w /dev/full\nq\n2=\nQ\n' | run ed e1)"
fi
if [ "$(id -u)" != 0 ]; then
	check ed-write-device '9
9' "$(printf 'w /dev/null\nq\n' | run ed e1)"
	# What was printed comes before what is written to standard output.
	check ed-write-stdout '9
ab
ab
漢é
9' "$(printf '1p\nw /dev/stdout\nq\n' | run ed e1)"
	# A name that gives a descriptor held already is written where that stands.
	printf '1p\nw /dev/stdout\nq\n' | run_at alias INT e1 >out
	check ed-write-held '9
ab
ab
漢é
9' "$(cat out)"
	echo old >log
	printf 'w /dev/stdout\nq\n' | run_at alias INT -s e1 >>log
	check ed-write-appending 'old
ab
漢é' "$(cat log)"
fi

# A call that fails before or after the writing fails the write.  Only a failure
# before anything in the file changed leaves the buffer as unchanged.
for call in lseek fcntl ftruncate; do
	echo old >f5
	check ed-fail-$call '9
?
?
2' "$(printf 'w f5\nq\n2=\nQ\n' | run_at fail-$call INT e1)"
	check ed-fail-$call-file old "$(cat f5)"
done
echo old >f5
check ed-fail-fstat '9
?' "$(printf 'w f5\nq\n2=\nQ\n' | run_at fail-fstat INT e1)"
check ed-fail-fstat-file old "$(cat f5)"
echo old >f5
check ed-fail-close '9
?
?
2' "$(printf 'w f5\nq\n2=\nQ\n' | run_at fail-close INT e1)"
check ed-fail-close-file "$(cat e1)" "$(cat f5)"

# The end of a terminal's input ends a, i and c, and commands follow it.
check ed-input-ended-terminal one "$(/usr/bin/python3 -I "$ROOT/tests/text-regex-tools-host-tty.py" "$BIN/ed")"

# A script from a pipe that ends inside a command ends ed (status 1 when modified).
check ed-input-ended-pipe '?
1' "$(printf 'a\none\n' | run ed; echo $?)"
check ed-input-ended-partial '?
1' "$(printf 'a\none' | run ed; echo $?)"

# wq is refused, and makes no file named q.
wq_dir=$(mktemp -d "$WORK/files/wq.XXXXXX")
check ed-wq '9
?
?
9' "$(cd "$wq_dir" && printf 'wq\nwq e4\nw e4\nq\n' | run ed ../e1)"
check ed-wq-file '' "$(ls "$wq_dir" | grep '^q$')"

# A global command that matches no line leaves earlier changes unsaved.
check ed-global-no-match '9
?' "$(printf '1d\ng/zz/d\nq\nQ\n' | run ed e1)"

# A read that fails closes its file, so that many of them use up no descriptor.
check ed-read-closed 9 "$( (ulimit -n 20; { i=0; while [ $i -lt 40 ]; do echo 'r .'; i=$((i + 1)); done; echo 'r e1'; echo Q; } | run ed) | tail -n 1)"

# A read that fails part way leaves the buffer unchanged.
check ed-read-failed '?
0' "$(printf 'r e1\n=\nq\n' | run_at ferror INT)"

# Lines inserted by a or i before a failure stay, and count as a change.
check ed-append-partial-fail '?
?
first' "$(printf 'a\nfirst\nsecond\nq\n1p\nQ\n' | run_at fail-insert-2 INT)"
check ed-insert-partial-fail '9
?
?
first' "$(printf '1i\nfirst\nsecond\nq\n1p\nQ\n' | run_at fail-insert-4 INT e1)"

# A pipe whose reader is gone fails the write and not ed; SIGPIPE is as it was after it.
seq 20000 >big
[ -p p1 ] || mkfifo p1
timeout 20 head -c 1 p1 >head.out &
check ed-write-fifo-closed '108894
?
2' "$(printf 'w p1\n2p\nQ\n' | run_at defaults INT big)"
wait
{
	printf 'w w5\n1,$p\nQ\n' | run_at defaults INT -s big
	echo $? >pipe.status
} | true
check ed-write-pipe-restored 141 "$(cat pipe.status)"

# A write that passes the limit of the file size fails, and does not end ed.
check ed-write-size-limit '108894
?
?
2' "$( (ulimit -f 8; printf 'w big2\nq\n2=\nQ\n' | run_at defaults INT big) )"

# SIGINT, SIGHUP and SIGTERM before the old contents go end ed at once; after
# that they wait until the file is whole.
for signal in INT HUP TERM; do
	case $signal in
	INT) status=130 ;;
	HUP) status=129 ;;
	TERM) status=143 ;;
	esac
	seq 100 >s1
	got=$(printf 'w s1\nQ\n' | run_at fstat $signal e1; echo $?)
	check ed-signal-before-$signal "9
$status" "$got"
	check ed-signal-before-file-$signal "$(seq 100)" "$(cat s1)"
	seq 100 >s2
	got=$(printf 'w s2\nQ\n' | run_at ftruncate $signal e1; echo $?)
	check ed-signal-held-$signal "9
$status" "$got"
	check ed-signal-held-file-$signal "$(cat e1)" "$(cat s2)"
done

# Another kind of file does not hold them back.
if [ "$(id -u)" != 0 ]; then
	got=$(printf 'w /dev/null\nQ\n' | run_at fsync INT e1; echo $?)
	check ed-signal-device '9
130' "$got"
fi

# Address ranges, searches, offsets, delimiter escapes and empty-line advance.
printf 'foo\nbar\nbaz\n' >ea
check ed-addr-comma 'foo
bar
baz' "$(printf ',p\nQ\n' | run ed -s ea)"
check ed-addr-comma-sub 'fXo
bar
baz' "$(printf ',s/o/X/\n,p\nQ\n' | run ed -s ea)"
check ed-addr-trailing-comma bar "$(printf '2,p\nQ\n' | run ed -s ea)"
check ed-addr-leading-comma 'foo
bar' "$(printf ',2p\nQ\n' | run ed -s ea)"
check ed-addr-trailing-semi foo "$(printf '1;p\nQ\n' | run ed -s ea)"
check ed-addr-semi 'bar
bar
baz' "$(printf '2\n;p\nQ\n' | run ed -s ea)"
check ed-addr-double-comma baz "$(printf ',,p\nQ\n' | run ed -s ea)"
check ed-addr-three 'foo
bar' "$(printf '3,1,2p\nQ\n' | run ed -s ea)"
check ed-addr-three-trailing foo "$(printf '3,1,p\nQ\n' | run ed -s ea)"
check ed-addr-reversed '?' "$(printf '2,1p\nQ\n' | run ed -s ea)"
check ed-addr-search-fwd bar "$(printf '/bar/p\nQ\n' | run ed -s ea)"
check ed-addr-search-unclosed bar "$(printf '/bar\nQ\n' | run ed -s ea)"
check ed-addr-search-wrap bar "$(printf '/ba/p\nQ\n' | run ed -s ea)"
check ed-addr-search-back 'foo
baz' "$(printf '1\n?ba?p\nQ\n' | run ed -s ea)"
check ed-addr-search-current baz "$(printf '/baz/p\nQ\n' | run ed -s ea)"
check ed-addr-search-miss '?' "$(printf '/zz/p\nQ\n' | run ed -s ea)"
check ed-addr-search-empty '?' "$(printf '//p\nQ\n' | run ed -s ea)"
check ed-addr-search-reuse 'bar
baz' "$(printf '/ba/\n//p\nQ\n' | run ed -s ea)"
check ed-addr-search-after-g 'foo
foo' "$(printf 'g/o/p\n//p\nQ\n' | run ed -s ea)"
check ed-addr-sub-reuse X "$(printf '/bar/s//X/\n2p\nQ\n' | run ed -s ea)"
check ed-addr-search-comma bar "$(printf '/bar/,/ba/p\nQ\n' | run ed -s ea)"
check ed-addr-search-semi 'bar
baz' "$(printf '/bar/;/ba/p\nQ\n' | run ed -s ea)"
check ed-addr-mixed-search 'foo
bar
baz' "$(printf '1,/baz/p\nQ\n' | run ed -s ea)"
printf 'a/b\n' >es1
printf 'a?b\n' >es2
check ed-addr-esc-slash 'a/b' "$(printf '/a\\/b/p\nQ\n' | run ed -s es1)"
check ed-addr-esc-quest 'a?b' "$(printf '?a\\?b?p\nQ\n' | run ed -s es2)"
check ed-addr-off-dollar bar "$(printf '$-1p\nQ\n' | run ed -s ea)"
check ed-addr-off-minus foo "$(printf -- '--p\nQ\n' | run ed -s ea)"
check ed-addr-off-search bar "$(printf '/foo/+1p\nQ\n' | run ed -s ea)"
check ed-addr-off-semi 'foo
bar' "$(printf '1;+1p\nQ\n' | run ed -s ea)"
check ed-addr-off-comma-oob '?' "$(printf '1,+1p\nQ\n' | run ed -s ea)"
check ed-addr-blank-next 'foo
bar' "$(printf '1\n\nQ\n' | run ed -s ea)"
check ed-addr-blank-oob '?' "$(printf '\nQ\n' | run ed -s ea)"
check ed-addr-empty-comma '?' "$(printf ',p\nQ\n' | run ed -s e3)"
check ed-addr-empty-search '?' "$(printf '/a/p\nQ\n' | run ed -s e3)"

# Global command range, subcommands with addresses, and non-matching s inside g.
check ed-global-eq '3
3' "$(printf 'g/ba/=\nQ\n' | run ed -s ea)"
check ed-global-dot-eq '2
3' "$(printf 'g/ba/.=\nQ\n' | run ed -s ea)"
check ed-global-num "$(printf '2\tbar\n3\tbaz')" "$(printf 'g/ba/n\nQ\n' | run ed -s ea)"
check ed-global-range 'bar
baz' "$(printf '2,3g/./p\nQ\n' | run ed -s ea)"
check ed-global-subrange 'foo
bar
baz' "$(printf 'g/foo/.,/baz/p\nQ\n' | run ed -s ea)"
check ed-global-sub-skip 'foo
bar
baQ' "$(printf 'g/./s/z/Q/\n,p\nQ\n' | run ed -s ea)"
check ed-s-cur-last-changed '3' "$(printf ',s/a/A/\n.=\nQ\n' | run ed -s ea | tail -n 1)"
check ed-s-cur-last-changed-2 '2' "$(printf '1,3s/bar/BAR/\n.=\nQ\n' | run ed -s ea)"
check ed-addr-0a 'top
foo
bar
baz' "$(printf '0a\ntop\n.\n,p\nQ\n' | run ed -s ea)"
check ed-addr-0i 'top
foo
bar
baz' "$(printf '0i\ntop\n.\n,p\nQ\n' | run ed -s ea)"
check ed-addr-0c 'top
bar
baz' "$(printf '0c\ntop\n.\n,p\nQ\n' | run ed -s ea)"
check ed-addr-0eq '0' "$(printf '0=\nQ\n' | run ed -s ea)"
check ed-neg-0p '?' "$(printf '0p\nQ\n' | run ed -s ea)"
check ed-neg-0d '?' "$(printf '0d\nQ\n' | run ed -s ea)"
check ed-neg-0s '?' "$(printf '0s/a/b/\nQ\n' | run ed -s ea)"
check ed-neg-unset-mark '?' "$(printf "'ap\nQ\n" | run ed -s ea)"
check ed-neg-bad-re-keeps-prev 'bar
?
bar' "$(printf '/bar/p\n/[/p\n//p\nQ\n' | run ed -s ea)"

# Stage B: j, k, l, m, t, P, h, H, u, s flags/%/split, suffixes, and negative guards.
check ed-b-j 'foobar
baz' "$(printf '1,2j\n,p\nQ\n' | run ed -s ea)"
check ed-b-j-single 'foo
bar
baz' "$(printf '2j\n,p\nQ\n' | run ed -s ea)"
check ed-b-m-before 'baz
foo
bar' "$(printf '3m0\n,p\nQ\n' | run ed -s ea)"
check ed-b-m-after 'bar
baz
foo' "$(printf '1m$\n,p\nQ\n' | run ed -s ea)"
check ed-b-m-inside '?' "$(printf '1,3m2\nQ\n' | run ed -s ea)"
check ed-b-m-noop 'foo
bar
baz' "$(printf '1,$m0\n,p\nQ\n' | run ed -s ea)"
check ed-b-t 'foo
bar
foo
bar
baz' "$(printf '1,2t2\n,p\nQ\n' | run ed -s ea)"
check ed-b-k-move 'bar
bar
baz
foo' "$(printf '2ka\n1m$\n'\''ap\n,p\nQ\n' | run ed -s ea)"
check ed-b-k-del-undo '?
bar' "$(printf '2ka\n2d\n'\''ap\nu\n'\''ap\nQ\n' | run ed -s ea)"
check ed-b-u-twice 'bar
baz' "$(printf '1d\nu\nu\n,p\nQ\n' | run ed -s ea)"
check ed-b-l 'a\tb\\c\$d$' "$(printf 'a\na\tb\\c$d\n.\n1l\nQ\n' | run ed -s)"
check ed-b-s-2g 'aXaaX' "$(printf 'a\naaaaa\n.\n1s/a/X/2\n1s/a/X/4g\n1p\nQ\n' | run ed -s)"
check ed-b-s-noclose 'fXo' "$(printf '1s/o/X\nQ\n' | run ed -s ea)"
check ed-b-s-percent 'fXo
bXr
baz' "$(printf '1s/o/X/\n2s/a/%%\n,p\nQ\n' | run ed -s ea | tail -n 3)"
check ed-b-s-split 'a
b' "$(printf 'a\na,b\n.\n1s/,/\\\n/\n,p\nQ\n' | run ed -s)"
check ed-b-suffix-d 'baz' "$(printf '2dp\nQ\n' | run ed -s ea)"
check ed-b-P '*foo
*' "$(printf 'P\n1p\nQ\n' | run ed -s ea)"
check ed-b-h-H '?
address out of range
address out of range
?
address out of range' "$(printf '99p\nh\nH\n99p\nQ\n' | run ed -s ea)"
check ed-b-neg-garbage '?
?
?' "$(printf '1px\n1dx\nkA\nQ\n' | run ed -s ea)"

# File edit/read/write/shell commands (e/E/r/w/f/!), warnings, and empty writes.
check ed-c-q-twice '?' "$(printf '1d\nq\nq\n' | run ed -s ea)"
check ed-c-q-between '?
bar
?' "$(printf '1d\nq\n1p\nq\nQ\n' | run ed -s ea)"
check ed-c-1w-keeps-mod '?
ea' "$(printf '1d\n1w ec1\nq\nf\nQ\n' | run ed -s ea)"
check ed-c-w-pipe-keeps-mod 'foo
bar
baz
?' "$(printf '1s/f/f/\nw !cat\nq\nQ\n' | run ed -s ea)"
check ed-c-r-pipe 'hello
world' "$(printf 'r !printf "hello\\nworld\\n"\n,p\nQ\n' | run ed -s)"
check ed-c-e-pipe 'hello
ea' "$(printf 'e !printf "hello\\n"\n,p\nf\nQ\n' | run ed -s ea)"
check ed-c-shell-pct 'echo ea
ea
!' "$(printf '!echo %%\nQ\n' | run ed ea | tail -n 3)"
check ed-c-shell-bang 'echo ea
ea
!
echo ea
ea
!' "$(printf '!echo %%\n!!\nQ\n' | run ed ea | tail -n 6)"
check ed-c-empty-w '0' "$(printf 'w ec_empty\nq\n' | run ed)"
check ed-c-empty-w-size '0' "$(wc -c < ec_empty | tr -d ' ')"
check ed-c-startup-new '0' "$(printf 'a\nnew\n.\nw\nq\n' | run ed -s "ec_new.$$"; echo $?)"
check ed-c-startup-new-body 'new' "$(cat "ec_new.$$")"
check ed-c-e-fail-keeps-buf '?
bar
ea' "$(printf '1d\nE ec_no_such_file\n1p\nf\nQ\n' | run ed -s ea)"
check ed-c-e-fail-then-w '?
?
bar
baz' "$(printf '1d\ne ec_no_such_file\ne ec_no_such_file\nw ec_after_e_fail\nQ\n' | run ed -s ea; cat ec_after_e_fail)"

# Global and interactive global commands (g, v, G, V), command lists, undo, and scale.
check ed-d-g-reverse 'baz
bar
foo' "$(printf 'g/^/m0\n,p\nQ\n' | run ed -s ea)"
printf 'x1\ny1\nx2\nx3\ny2\n' >ed1
check ed-d-g-del 'y1
y2' "$(printf 'g/x/d\n,p\nQ\n' | run ed -s ed1)"
check ed-d-g-del-pair 'y2' "$(printf 'g/x/.,+1d\n,p\nQ\n' | run ed -s ed1)"
check ed-d-g-append 'foo
X
Y
bar
baz' "$(printf 'g/foo/a\\\nX\\\nY\n,p\nQ\n' | run ed -s ea)"
check ed-d-g-insert 'X
foo
bar
baz' "$(printf 'g/foo/i\\\nX\n,p\nQ\n' | run ed -s ea)"
check ed-d-g-change 'X
bar
baz' "$(printf 'g/foo/c\\\nX\n,p\nQ\n' | run ed -s ea)"
check ed-d-g-undo 'foo
bar
baz' "$(printf 'g/^/m0\nu\n,p\nQ\n' | run ed -s ea)"
check ed-d-g-err-undo '?
foo
bar
baz' "$(printf 'g/o/s/o/X/\\\n99p\nu\n,p\nQ\n' | run ed -s ea)"
check ed-d-v 'foo' "$(printf 'v/ba/p\nQ\n' | run ed -s ea)"
check ed-d-G-exact 'bar
baz
foo
bAr
bAz' "$(printf 'G/ba/\ns/a/A/\n&\n,p\nQ\n' | run ed -s ea)"
check ed-d-G-skip 'bar
baz
foo
bar
bAz' "$(printf 'G/ba/\n\ns/a/A/\n,p\nQ\n' | run ed -s ea)"
check ed-d-V 'foo
FOO
bar
baz' "$(printf 'V/ba/\ns/foo/FOO/\n,p\nQ\n' | run ed -s ea)"
check ed-d-neg-nest '?
?' "$(printf 'g/o/g/a/p\ng/o/!echo hi\nQ\n' | run ed -s ea)"
check ed-d-neg-G-a 'bar
?' "$(printf 'G/ba/\na\nQ\n' | run ed -s ea)"
seq 1 10000 >ed_10k
check ed-d-scale-10k '10000
1' "$(timeout 5 "$BIN/ed" -s ed_10k <<'EOF'
g/^/m0
1p
$p
Q
EOF
)"
yes 'x' | head -n 100000 | awk '{print (NR % 2 == 0) ? "x" : "a"}' >ed_100k
check ed-d-scale-100k-del '50000' "$(timeout 5 "$BIN/ed" -s ed_100k <<'EOF'
g/x/d
$=
Q
EOF
)"
check ed-d-scale-100k-sub 'b' "$(timeout 5 "$BIN/ed" -s ed_100k <<'EOF'
,s/a/b/g
1p
Q
EOF
)"

# Signal handling: SIGINT continues, SIGHUP/SIGTERM write ed.hup mode 0600, O_NOFOLLOW guards symlinks.
int_dir=$(mktemp -d "$WORK/files/int.XXXXXX")
mkfifo "$int_dir/in"
(
	cd "$int_dir" || exit 1
	exec "$BIN/ed" -s <"$int_dir/in" >"$int_dir/out" 2>/dev/null
) &
int_pid=$!
exec 3>"$int_dir/in"
printf 'a\nfirst\n.\n' >&3
sleep 0.3
kill -INT "$int_pid" 2>/dev/null || true
sleep 0.3
printf '1p\nQ\n' >&3
exec 3>&-
wait "$int_pid"
int_status=$?
check ed-e-int-continues '
?
first' "$(cat "$int_dir/out")"
check ed-e-int-status 1 "$int_status"

hup_dir=$(mktemp -d "$WORK/files/hup.XXXXXX")
mkfifo "$hup_dir/in"
mkdir -p "$hup_dir/home"
(
	cd "$hup_dir" || exit 1
	exec env HOME="$hup_dir/home" "$BIN/ed" -s <"$hup_dir/in" >/dev/null 2>&1
) &
hup_pid=$!
exec 3>"$hup_dir/in"
printf 'a\nsaved-line\n.\n' >&3
sleep 0.3
kill -HUP "$hup_pid" 2>/dev/null || true
exec 3>&-
wait "$hup_pid"
hup_status=$?
check ed-e-hup-status 1 "$hup_status"
check ed-e-hup-body 'saved-line' "$(cat "$hup_dir/ed.hup")"
check ed-e-hup-mode '-rw-------' "$(ls -l "$hup_dir/ed.hup" | cut -c1-10)"

# SIGTERM saves ed.hup as well, preserving embedded NUL bytes.
term_dir=$(mktemp -d "$WORK/files/term.XXXXXX")
mkfifo "$term_dir/in"
mkdir -p "$term_dir/home"
(
	cd "$term_dir" || exit 1
	exec env HOME="$term_dir/home" "$BIN/ed" -s <"$term_dir/in" >/dev/null 2>&1
) &
term_pid=$!
exec 3>"$term_dir/in"
printf 'a\na\000b\n.\n' >&3
sleep 0.3
kill -TERM "$term_pid" 2>/dev/null || true
exec 3>&-
wait "$term_pid"
term_status=$?
check ed-e-term-status 1 "$term_status"
check ed-e-term-nul "$(printf 'a\000b\n' | hex)" "$(hex <"$term_dir/ed.hup")"

# Unmodified buffer on SIGHUP does not create ed.hup.
hup_unmod=$(mktemp -d "$WORK/files/hup-unmod.XXXXXX")
mkfifo "$hup_unmod/in"
mkdir -p "$hup_unmod/home"
(
	cd "$hup_unmod" || exit 1
	exec env HOME="$hup_unmod/home" "$BIN/ed" -s "$WORK/files/ea" <"$hup_unmod/in" >/dev/null 2>&1
) &
hup_pid=$!
exec 3>"$hup_unmod/in"
sleep 0.3
kill -HUP "$hup_pid" 2>/dev/null || true
exec 3>&-
wait "$hup_pid"
hup_unmod_status=$?
check ed-e-neg-hup-unmod-status 1 "$hup_unmod_status"
check ed-e-neg-hup-unmod-nofile 0 "$([ -e "$hup_unmod/ed.hup" ] && echo 1 || echo 0)"

# Modified but empty buffer on SIGHUP does not create ed.hup.
hup_empty=$(mktemp -d "$WORK/files/hup-empty.XXXXXX")
mkfifo "$hup_empty/in"
mkdir -p "$hup_empty/home"
(
	cd "$hup_empty" || exit 1
	exec env HOME="$hup_empty/home" "$BIN/ed" -s "$WORK/files/ea" <"$hup_empty/in" >/dev/null 2>&1
) &
hup_pid=$!
exec 3>"$hup_empty/in"
printf '1,$d\n' >&3
sleep 0.3
kill -HUP "$hup_pid" 2>/dev/null || true
exec 3>&-
wait "$hup_pid" 2>/dev/null || true
check ed-e-neg-hup-empty-nofile 0 "$([ -e "$hup_empty/ed.hup" ] && echo 1 || echo 0)"

# Symlink ed.hup is not followed (O_NOFOLLOW); target stays intact and fallback uses $HOME/ed.hup.
hup_sym=$(mktemp -d "$WORK/files/hup-sym.XXXXXX")
mkfifo "$hup_sym/in"
mkdir -p "$hup_sym/home"
echo intact >"$hup_sym/target"
ln -s target "$hup_sym/ed.hup"
(
	cd "$hup_sym" || exit 1
	exec env HOME="$hup_sym/home" "$BIN/ed" -s <"$hup_sym/in" >/dev/null 2>&1
) &
hup_pid=$!
exec 3>"$hup_sym/in"
printf 'a\nnew-data\n.\n' >&3
sleep 0.3
kill -HUP "$hup_pid" 2>/dev/null || true
exec 3>&-
wait "$hup_pid" 2>/dev/null || true
check ed-e-neg-hup-symlink 'intact' "$(cat "$hup_sym/target")"
check ed-e-hup-fallback-home 'new-data' "$(cat "$hup_sym/home/ed.hup")"

check sed-dot 'XX' "$(echo '漢é' | run sed 's/./X/g')"
check sed-word-edges 'X漢éX aX' "$(echo '漢é a' | run sed 's/\b/X/g;s/Xa/a/')"

# grep -w: the letters and digits of the locale, and _, make a word.
check grep-w-before '' "$(echo '漢a' | run grep -w a)"
check grep-w-after '' "$(echo 'a漢' | run grep -w a)"
check grep-w-apart '漢 a' "$(echo '漢 a' | run grep -w a)"
check grep-w-only '漢' "$(echo '漢 漢a' | run grep -ow '漢')"
check grep-w-shorter "é漢
é" "$(echo 'é漢 é' | run grep -ow 'é漢*')"
check grep-w-inside '' "$(echo 'a-漢-' | run grep -ow -e '-漢-*')"

# A byte of another encoding in sed and grep.
check sed-bad-byte 'caf? X b' "$(run sed 's/foo/X/' l1 | LC_ALL=C tr '\351' '?')"
check sed-bad-byte-empty 'XcXaXfX?X' "$(printf 'caf\351\n' | run sed 's/x*/X/g' | LC_ALL=C tr '\351' '?')"
check grep-bad-byte 1 "$(run grep -c foo l1)"
check grep-bad-byte-word 'caf? foo b' "$(run grep -w foo l1 | LC_ALL=C tr '\351' '?')"

# The first and the last byte that only continue a character are none themselves.
check sed-lone-0x80 '<a>?<b>' "$(printf 'a\200b\n' | run sed 's/./<&>/g' | LC_ALL=C tr '\200' '?')"
check sed-lone-0xbf '<a>?<b>' "$(printf 'a\277b\n' | run sed 's/./<&>/g' | LC_ALL=C tr '\277' '?')"

# An empty back reference reads no character, also right after such a byte.
check sed-empty-backref '?<>' "$(printf '\377b\n' | run sed 's/\(x*\)\1b/<>/' | LC_ALL=C tr '\377' '?')"
check sed-empty-backref-apart 'a?<>' "$(printf 'a\377b\n' | run sed 's/\(x*\)y*\1b/<>/' | LC_ALL=C tr '\377' '?')"
check sed-empty-backref-latin1 'caf?<>' "$(printf 'caf\351b\n' | run sed 's/\(x*\)\1b/<>/' | LC_ALL=C tr '\351' '?')"

# awk's positions and lengths are in characters of the locale.
chars() {
	run awk "BEGIN{$1}"
}
check awk-length-substr-index '4 いう 3' "$(chars 'print length("あいうx"), substr("あいうx",2,2), index("あいうx","う")')"
check awk-match '3 3 1' "$(chars 'r = match("あいうx",/う/); print r, RSTART, RLENGTH')"
check awk-match-none '0 0 -1' "$(chars 'r = match("あいう",/x/); print r, RSTART, RLENGTH')"
check awk-substr-before-start 'あい あいう' "$(chars 'print substr("あいう",0,2), substr("あいう",-1)')"
check awk-substr-mixed 'bい|あbい||あ' "$(chars 'print substr("aあbい",3,2) "|" substr("aあbい",2) "|" substr("aあ",3) "|" substr("aあbい",2,1)')"
check awk-substr-past-end '' "$(chars 'print substr("あいう",4)')"
check awk-substr-huge-length う "$(chars 'print substr("あいう",3,1e30)')"
check awk-substr-fraction い "$(chars 'print substr("あいう",2,1.9)')"
check awk-substr-bad-byte "$(printf '\377\n' | hex)" "$(chars 'print substr("a\377い",2,1)' | hex)"
check awk-width-precision '[  あ][あ  ][あい]' "$(chars 'printf "[%3s][%-3s][%.2s]", "あ", "あ", "あいう"')"
check awk-width-mixed '[aあ  ][あい]' "$(chars 'printf "[%-4s][%.4s]", "aあ", "あい"')"
check awk-c '漢あéĀ' "$(chars 'printf "%c%c%c%c", "漢字", 12354, 233, 256')"
check awk-c-width '[  あ][    あ]' "$(chars 'printf "[%3c][%5.1s]", "あ", "あい"')"
check awk-c-codes "$(printf '\304\254\000\377' | hex)" "$(chars 'printf "%c%c%c", 300, 1114112, -1' | hex)"
check awk-case 'ÉAß éaā' "$(chars 'print toupper("éaß"), tolower("ÉAĀ")')"
check awk-case-shorter 'ASB 3' "$(chars 's = toupper("aſb"); print s, length(s)')"
check awk-case-bad-byte "$(printf 'A\377\303\211\n' | hex)" "$(chars 'print toupper("a\377é")' | hex)"
check awk-fs-empty '2 2 い い' "$(echo 'あい' | run awk 'BEGIN{FS=""} {print split("あい",a,""), NF, a[2], $2}')"
check awk-match-groups '3 1 2 2 い' "$(chars 'match("xあいy",/(あ)(い)/,m); print m[2,"start"], m[2,"length"], m[0,"start"], m[0,"length"], m[2]')"
check awk-bad-byte-count '3 3' "$(chars 's = "a\377い"; print length(s), index(s,"い")')"
check awk-cut-short-count 3 "$(chars 'print length("a\343\201")')"
check awk-index-inside 0 "$(chars 'print index("aあ","\201")')"
check awk-index-empty 1 "$(chars 'print index("あ","")')"
check awk-length-record '2 2 2' "$(echo 'あい' | run awk '{print length, length(), length($0)}')"

# grep: a NUL byte inside a line does not hide text after it from a regex.
check_grep_nul() {
	tag=$1
	printf 'foo\000bar\n' >nul-before
	printf 'bar\000foo\n' >nul-after
	printf 'foo\000foo\n' >nul-both
	printf '\000foo\n' >nul-start
	printf 'foo\000\n' >nul-end
	printf 'a\000\000foo\n' >nul-two

	# -q: exit status across before, after, both, start, end, two NULs.
	check "$tag-grep-nul-q-before" 0 "$(run grep -q foo nul-before; echo $?)"
	check "$tag-grep-nul-q-after" 0 "$(run grep -q foo nul-after; echo $?)"
	check "$tag-grep-nul-q-both" 0 "$(run grep -q foo nul-both; echo $?)"
	check "$tag-grep-nul-q-start" 0 "$(run grep -q foo nul-start; echo $?)"
	check "$tag-grep-nul-q-end" 0 "$(run grep -q foo nul-end; echo $?)"
	check "$tag-grep-nul-q-two" 0 "$(run grep -q foo nul-two; echo $?)"

	# -c, -a, -aq, -i, -v.
	check "$tag-grep-nul-c-after" 1 "$(run grep -c foo nul-after)"
	check "$tag-grep-nul-c-two" 1 "$(run grep -c foo nul-two)"
	check "$tag-grep-nul-aq-after" 0 "$(run grep -aq foo nul-after; echo $?)"
	check "$tag-grep-nul-a-after" "$(hex <nul-after)" "$(run grep -a foo nul-after | hex)"
	check "$tag-grep-nul-i-after" 0 "$(run grep -iq FOO nul-after; echo $?)"
	check "$tag-grep-nul-v-after" 0 "$(run grep -vc foo nul-after)"
	check "$tag-grep-nul-v-miss" 1 "$(run grep -vc baz nul-after)"

	# -o: matches before, after, and both sides of a NUL byte.
	check "$tag-grep-nul-ao-after" 'foo' "$(run grep -ao foo nul-after)"
	check "$tag-grep-nul-ao-both" 'foo
foo' "$(run grep -ao foo nul-both)"
	check "$tag-grep-nul-ao-dot" "$(printf 'a\000\000f\n' | hex)" "$(run grep -ao 'a..f' nul-two | hex)"

	# -w: NUL is not a word character, so it bounds words on both sides.
	check "$tag-grep-nul-w-after" 0 "$(run grep -qw foo nul-after; echo $?)"
	check "$tag-grep-nul-w-start" 0 "$(run grep -qw foo nul-start; echo $?)"
	check "$tag-grep-nul-w-end" 0 "$(run grep -qw foo nul-end; echo $?)"
	check "$tag-grep-nul-w-two" 0 "$(run grep -qw foo nul-two; echo $?)"
	check "$tag-grep-nul-w-no-join" 1 "$(run grep -qw barfoo nul-after; echo $?)"

	# -x: whole line includes embedded NUL bytes.
	check "$tag-grep-nul-x-after" 0 "$(run grep -qx 'bar.foo' nul-after; echo $?)"
	check "$tag-grep-nul-x-prefix-only" 1 "$(run grep -qx 'bar' nul-after; echo $?)"
	check "$tag-grep-nul-x-end" 0 "$(run grep -qx 'foo.' nul-end; echo $?)"

	# Anchors ^ and $: NUL does not start or end a line.
	check "$tag-grep-nul-bol-after" 1 "$(run grep -q '^foo' nul-after; echo $?)"
	check "$tag-grep-nul-bol-start" 1 "$(run grep -q '^foo' nul-start; echo $?)"
	check "$tag-grep-nul-bol-dot" 0 "$(run grep -q '^.foo$' nul-start; echo $?)"
	check "$tag-grep-nul-eol-after" 0 "$(run grep -q 'foo$' nul-after; echo $?)"
	check "$tag-grep-nul-eol-before" 1 "$(run grep -q 'foo$' nul-before; echo $?)"
	check "$tag-grep-nul-eol-end" 1 "$(run grep -q 'foo$' nul-end; echo $?)"
	check "$tag-grep-nul-eol-two" 0 "$(run grep -q 'foo$' nul-two; echo $?)"

	# -z: NUL ends lines, so lines separated by NUL contain newlines, not NUL.
	check "$tag-grep-nul-z" "$(printf 'foo\nbar\000' | hex)" "$(printf 'foo\nbar\000baz\000' | run grep -z bar | hex)"

	# Parity with -F on every input.
	for f in nul-before nul-after nul-both nul-start nul-end nul-two; do
		check "$tag-grep-nul-F-parity-$f" "$(run grep -Fc foo "$f")" "$(run grep -c foo "$f")"
	done
}
check_grep_nul utf8
printf '漢\000é\n' >nul-utf8
check utf8-grep-nul-mb-after 0 "$(run grep -q 'é' nul-utf8; echo $?)"
check utf8-grep-nul-mb-dot 0 "$(run grep -qx '漢.é' nul-utf8; echo $?)"
check utf8-grep-nul-mb-eol 0 "$(run grep -q 'é$' nul-utf8; echo $?)"
check utf8-grep-nul-mb-word 0 "$(run grep -qw 'é' nul-utf8; echo $?)"

# sed address_matches: embedded NUL bytes do not stop regex address matching.
check_sed_nul() {
	tag=$1
	check "$tag-sed-nul-addr-before" "$(hex <nul-before)" "$(run sed -n '/foo/p' nul-before | hex)"
	check "$tag-sed-nul-addr-after" "$(hex <nul-after)" "$(run sed -n '/foo/p' nul-after | hex)"
	check "$tag-sed-nul-addr-both" "$(hex <nul-both)" "$(run sed -n '/foo/p' nul-both | hex)"
	check "$tag-sed-nul-addr-start" "$(hex <nul-start)" "$(run sed -n '/foo/p' nul-start | hex)"
	check "$tag-sed-nul-addr-end" "$(hex <nul-end)" "$(run sed -n '/foo/p' nul-end | hex)"
	check "$tag-sed-nul-addr-two" "$(hex <nul-two)" "$(run sed -n '/foo/p' nul-two | hex)"
	check "$tag-sed-nul-addr-neg" '' "$(run sed -n '/foo/!p' nul-after | hex)"

	# Anchors and dot across embedded NUL bytes.
	check "$tag-sed-nul-addr-bol-after" '' "$(run sed -n '/^foo/p' nul-after | hex)"
	check "$tag-sed-nul-addr-bol-start" '' "$(run sed -n '/^foo/p' nul-start | hex)"
	check "$tag-sed-nul-addr-bol-dot" "$(hex <nul-start)" "$(run sed -n '/^.foo$/p' nul-start | hex)"
	check "$tag-sed-nul-addr-eol-after" "$(hex <nul-after)" "$(run sed -n '/foo$/p' nul-after | hex)"
	check "$tag-sed-nul-addr-eol-before" '' "$(run sed -n '/foo$/p' nul-before | hex)"
	check "$tag-sed-nul-addr-eol-end" '' "$(run sed -n '/foo$/p' nul-end | hex)"
	check "$tag-sed-nul-addr-eol-two" "$(hex <nul-two)" "$(run sed -n '/foo$/p' nul-two | hex)"
	check "$tag-sed-nul-addr-dot-after" "$(hex <nul-after)" "$(run sed -n '/bar.foo/p' nul-after | hex)"
	check "$tag-sed-nul-addr-dot-two" "$(hex <nul-two)" "$(run sed -n '/a..f/p' nul-two | hex)"

	# I and M flags, empty regex reusing last_regex, and range addresses.
	check "$tag-sed-nul-addr-icase" "$(hex <nul-after)" "$(run sed -n '/FOO/Ip' nul-after | hex)"
	printf 'a\000b\nfoo\n' >sed-nul-ml1
	printf 'foo\000b\nbar\n' >sed-nul-ml2
	check "$tag-sed-nul-addr-multiline-hit" "$(hex <sed-nul-ml1)" "$(run sed -n 'N;/^foo$/Mp' sed-nul-ml1 | hex)"
	check "$tag-sed-nul-addr-multiline-miss" '' "$(run sed -n 'N;/^foo$/Mp' sed-nul-ml2 | hex)"
	check "$tag-sed-nul-addr-empty-reuse" "$(hex <nul-after)" "$(run sed -n '/foo/{//p;}' nul-after | hex)"
	check "$tag-sed-nul-addr-empty-from-s" "$(printf 'bar\000foo_new\n' | hex)" "$(run sed -n 's/foo/foo_new/;//p' nul-after | hex)"
	check "$tag-sed-nul-addr-empty-to-s" "$(printf 'bar\000BAR\n' | hex)" "$(run sed -n '/foo/{s//BAR/p;}' nul-after | hex)"
	printf 'x\na\000start\nmid\nb\000end\ny\n' >sed-nul-range
	check "$tag-sed-nul-addr-range" "$(printf 'a\000start\nmid\nb\000end\n' | hex)" "$(run sed -n '/start/,/end/p' sed-nul-range | hex)"
}
check_sed_nul utf8
check utf8-sed-nul-mb-after "$(hex <nul-utf8)" "$(run sed -n '/é/p' nul-utf8 | hex)"
check utf8-sed-nul-mb-dot "$(hex <nul-utf8)" "$(run sed -n '/^漢.é$/p' nul-utf8 | hex)"
check utf8-sed-nul-mb-eol "$(hex <nul-utf8)" "$(run sed -n '/é$/p' nul-utf8 | hex)"

# awk 3-arg match: embedded NUL bytes do not stop group capture.
check_awk_match_nul() {
	tag=$1
	check "$tag-awk-match-nul-before" '1 1 3|1 3 foo|1 3 foo' "$(run awk '{r=match($0,/(foo)/,a); printf "%d %d %d|%d %d %s|%d %d %s", r, RSTART, RLENGTH, a[0,"start"], a[0,"length"], a[0], a[1,"start"], a[1,"length"], a[1]}' nul-before)"
	check "$tag-awk-match-nul-after" '5 5 3|5 3 foo|5 1 f|6 2 oo' "$(run awk '{r=match($0,/(f)(oo)/,a); printf "%d %d %d|%d %d %s|%d %d %s|%d %d %s", r, RSTART, RLENGTH, a[0,"start"], a[0,"length"], a[0], a[1,"start"], a[1,"length"], a[1], a[2,"start"], a[2,"length"], a[2]}' nul-after)"
	check "$tag-awk-match-nul-both" "$(printf '1 1 7|1 7 foo\000foo|1 3 foo|5 3 foo' | hex)" "$(run awk '{r=match($0,/(foo).(foo)/,a); printf "%d %d %d|%d %d %s|%d %d %s|%d %d %s", r, RSTART, RLENGTH, a[0,"start"], a[0,"length"], a[0], a[1,"start"], a[1,"length"], a[1], a[2,"start"], a[2,"length"], a[2]}' nul-both | hex)"
	check "$tag-awk-match-nul-start" '2 2 3|2 3 foo|2 3 foo' "$(run awk '{r=match($0,/(foo)/,a); printf "%d %d %d|%d %d %s|%d %d %s", r, RSTART, RLENGTH, a[0,"start"], a[0,"length"], a[0], a[1,"start"], a[1,"length"], a[1]}' nul-start)"
	check "$tag-awk-match-nul-end" "$(printf '1 1 4|1 4 foo\000|4 1 \000' | hex)" "$(run awk '{r=match($0,/(foo)(.)/,a); printf "%d %d %d|%d %d %s|%d %d %s", r, RSTART, RLENGTH, a[0,"start"], a[0,"length"], a[0], a[2,"start"], a[2,"length"], a[2]}' nul-end | hex)"
	check "$tag-awk-match-nul-end-eol" '0 0 -1 0' "$(run awk '{r=match($0,/foo$/,a); printf "%d %d %d %d", r, RSTART, RLENGTH, (0 in a)}' nul-end)"
	check "$tag-awk-match-nul-two" '4 4 3|4 3 foo|4 3 foo' "$(run awk '{r=match($0,/(foo)$/,a); printf "%d %d %d|%d %d %s|%d %d %s", r, RSTART, RLENGTH, a[0,"start"], a[0,"length"], a[0], a[1,"start"], a[1,"length"], a[1]}' nul-two)"
}
check_awk_match_nul utf8
printf '漢\000あい\000é\n' >awk-nul-utf8
check utf8-awk-match-nul-mb "$(printf '3 3 4|3 4 あい\000é|3 1 あ|4 1 い|6 1 é' | hex)" "$(run awk '{r=match($0,/(あ)(い).(é)/,a); printf "%d %d %d|%d %d %s|%d %d %s|%d %d %s|%d %d %s", r, RSTART, RLENGTH, a[0,"start"], a[0,"length"], a[0], a[1,"start"], a[1,"length"], a[1], a[2,"start"], a[2,"length"], a[2], a[3,"start"], a[3,"length"], a[3]}' awk-nul-utf8 | hex)"

# awk regex RS: embedded NUL bytes do not hide record separators.
check_awk_rs_nul() {
	tag=$1
	check "$tag-awk-rs-nul-before" "$(printf '[a\000|,][b|]' | hex)" "$(printf 'a\000,b' | run awk -v RS='[,;]+' "$records" | hex)"
	check "$tag-awk-rs-nul-after" "$(printf '[a|,][\000b|]' | hex)" "$(printf 'a,\000b' | run awk -v RS='[,;]+' "$records" | hex)"
	check "$tag-awk-rs-nul-both" "$(printf '[a\000|,][\000b|]' | hex)" "$(printf 'a\000,\000b' | run awk -v RS='[,;]+' "$records" | hex)"
	check "$tag-awk-rs-nul-inside" "$(printf '[a|X\000Y][b|]' | hex)" "$(printf 'aX\000Yb' | run awk -v RS='X.Y' "$records" | hex)"
	check "$tag-awk-rs-nul-start" "$(printf '[\000a|,][b|]' | hex)" "$(printf '\000a,b' | run awk -v RS='[,;]+' "$records" | hex)"
	check "$tag-awk-rs-nul-end" "$(printf '[a|,][b\000|]' | hex)" "$(printf 'a,b\000' | run awk -v RS='[,;]+' "$records" | hex)"
	check "$tag-awk-rs-nul-two" "$(printf '[a\000\000|,][b|]' | hex)" "$(printf 'a\000\000,b' | run awk -v RS='[,;]+' "$records" | hex)"
	check "$tag-awk-rs-nul-empty-match" "$(printf '[p\000q|]' | hex)" "$(printf 'p\000q' | run awk -v RS='x*' "$records" | hex)"
	check "$tag-awk-rs-nul-paragraph" "$(printf '[a\000b|\n\n][c\000d|\n\n]' | hex)" "$(printf 'a\000b\n\nc\000d\n' | run awk -v RS='' "$records" | hex)"
	check "$tag-awk-rs-nul-eol-eof" "$(printf '[a\000b|X]' | hex)" "$(printf 'a\000bX' | run awk -v RS='X$' "$records" | hex)"
	check "$tag-awk-rs-nul-eol-mid" "$(printf '[a\000X\000b|]' | hex)" "$(printf 'a\000X\000b' | run awk -v RS='X$' "$records" | hex)"
	check "$tag-awk-rs-nul-eol-before" "$(printf '[aX\000b|]' | hex)" "$(printf 'aX\000b' | run awk -v RS='X$' "$records" | hex)"
	/usr/bin/python3 -c 'import sys; sys.stdout.buffer.write(b"a"*5000 + b"\0" + b"b"*5000 + b",c\0d")' >awk-rs-long1
	check "$tag-awk-rs-nul-long-record" '1:10001:1|2:3:0|' "$(run awk -v RS='[,;]+' '{printf "%d:%d:%d|", NR, length($0), length(RT)}' awk-rs-long1)"
	/usr/bin/python3 -c 'import sys; sys.stdout.buffer.write(b"a"*8190 + b"\0,,b")' >awk-rs-long2
	check "$tag-awk-rs-nul-long-boundary" '1:8191:2|2:1:0|' "$(run awk -v RS=',+' '{printf "%d:%d:%d|", NR, length($0), length(RT)}' awk-rs-long2)"
}
check_awk_rs_nul utf8
check utf8-awk-rs-nul-mb "$(printf '[漢\000|、][é|]' | hex)" "$(printf '漢\000、é' | run awk -v RS='[,、]+' "$records" | hex)"

# ed: embedded NUL bytes survive reading, printing, matching, substitution,
# global commands, undo, and writing.
check_ed_nul() {
	tag=$1

	# Read and write back preserves embedded NUL bytes byte-for-byte.
	printf 'w ed-nul-out\nq\n' | run ed -s nul-after
	check "$tag-ed-nul-roundtrip-after" "$(hex <nul-after)" "$(hex <ed-nul-out)"
	printf 'w ed-nul-out\nq\n' | run ed -s nul-two
	check "$tag-ed-nul-roundtrip-two" "$(hex <nul-two)" "$(hex <ed-nul-out)"
	printf 'w ed-nul-out\nq\n' | run ed -s nul-start
	check "$tag-ed-nul-roundtrip-start" "$(hex <nul-start)" "$(hex <ed-nul-out)"
	printf 'w ed-nul-out\nq\n' | run ed -s nul-end
	check "$tag-ed-nul-roundtrip-end" "$(hex <nul-end)" "$(hex <ed-nul-out)"

	# p and n write all bytes including embedded NULs.
	check "$tag-ed-nul-print" "$(hex <nul-after)" "$(printf '1p\nQ\n' | run ed -s nul-after | hex)"
	check "$tag-ed-nul-number" "$(printf '1\tbar\000foo\n' | hex)" "$(printf '1n\nQ\n' | run ed -s nul-after | hex)"

	# a, i, c accept embedded NULs; a dot followed by NUL does not end input.
	check "$tag-ed-nul-append-dot" "$(printf '.\000keep\na\000b\n' | hex)" "$(printf 'a\n.\000keep\na\000b\n.\n1,2p\nQ\n' | run ed -s | hex)"
	check "$tag-ed-nul-insert" "$(printf 'x\000y\nbar\000foo\n' | hex)" "$(printf '1i\nx\000y\n.\n,p\nQ\n' | run ed -s nul-after | hex)"
	check "$tag-ed-nul-change" "$(printf 'new\000val\n' | hex)" "$(printf '1c\nnew\000val\n.\n1p\nQ\n' | run ed -s nul-after | hex)"

	# r reads a file with NULs into the buffer; u preserves NULs both ways.
	check "$tag-ed-nul-read" "$(printf 'bar\000foo\na\000\000foo\n' | hex)" "$(printf 'r nul-two\n,p\nQ\n' | run ed -s nul-after | hex)"
	check "$tag-ed-nul-undo" "$(printf 'bar\000foo\nbar\000baz\n' | hex)" "$(printf '1s/foo/baz/\nu\n1p\nu\n1p\nQ\n' | run ed -s nul-after | hex)"

	# Forward and backward search across embedded NULs and anchors.
	check "$tag-ed-nul-search-fwd" "$(hex <nul-after)" "$(printf '/foo/p\nQ\n' | run ed -s nul-after | hex)"
	check "$tag-ed-nul-search-back" "$(hex <nul-after)" "$(printf '?foo?p\nQ\n' | run ed -s nul-after | hex)"
	check "$tag-ed-nul-search-dot" "$(hex <nul-two)" "$(printf '/a..f/p\nQ\n' | run ed -s nul-two | hex)"
	check "$tag-ed-nul-search-bol-miss" '?' "$(printf '/^foo/p\nQ\n' | run ed -s nul-after)"
	check "$tag-ed-nul-search-eol-hit" "$(hex <nul-after)" "$(printf '/foo$/p\nQ\n' | run ed -s nul-after | hex)"
	check "$tag-ed-nul-search-eol-miss" '?' "$(printf '/foo$/p\nQ\n' | run ed -s nul-end)"

	# Substitution before, after, across NULs, with &/backrefs and empty matches.
	check "$tag-ed-nul-sub-after" "$(printf 'bar\000baz\n' | hex)" "$(printf '1s/foo/baz/\n1p\nQ\n' | run ed -s nul-after | hex)"
	check "$tag-ed-nul-sub-both" "$(printf 'X\000X\n' | hex)" "$(printf '1s/foo/X/g\n1p\nQ\n' | run ed -s nul-both | hex)"
	check "$tag-ed-nul-sub-tail" "$(printf 'X\000foo\n' | hex)" "$(printf '1s/bar/X/\n1p\nQ\n' | run ed -s nul-after | hex)"
	check "$tag-ed-nul-sub-backref" "$(printf '[bar\000foo]\n' | hex)" "$(printf '1s/\\(bar.foo\\)/[\\1]/\n1p\nQ\n' | run ed -s nul-after | hex)"
	check "$tag-ed-nul-sub-empty" "$(printf 'XaX\000XbX\n' | hex)" "$(printf 'a\na\000b\n.\n1s/x*/X/g\n1p\nQ\n' | run ed -s | hex)"
	check "$tag-ed-nul-sub-split" "$(printf 'a\000\n\000foo\n' | hex)" "$(printf '1s/\\(.\\)\\(.\\)foo/\\1\\\n\\2foo/\n,p\nQ\n' | run ed -s nul-two | hex)"
	# m, t, j, l, w !cat, and g/v across embedded NULs.
	printf 'bar\000foo\nno\000hit\na\000\000foo\n' >ed-nul-lines
	check "$tag-ed-nul-m" "$(printf 'no\000hit\na\000\000foo\nbar\000foo\n' | hex)" "$(printf '1m$\n,p\nQ\n' | run ed -s ed-nul-lines | hex)"
	check "$tag-ed-nul-t" "$(printf 'bar\000foo\nno\000hit\na\000\000foo\nbar\000foo\n' | hex)" "$(printf '1t$\n,p\nQ\n' | run ed -s ed-nul-lines | hex)"
	check "$tag-ed-nul-j" "$(printf 'bar\000foono\000hit\na\000\000foo\n' | hex)" "$(printf '1,2j\n,p\nQ\n' | run ed -s ed-nul-lines | hex)"
	check "$tag-ed-nul-l" 'bar\000foo$' "$(printf '1l\nQ\n' | run ed -s nul-after)"
	check "$tag-ed-nul-w-pipe" "$(hex <ed-nul-lines)" "$(printf 'w !cat\nQ\n' | run ed -s ed-nul-lines | hex)"

	# g and v match across embedded NULs.
	check "$tag-ed-nul-global-p" "$(printf 'bar\000foo\na\000\000foo\n' | hex)" "$(printf 'g/foo/p\nQ\n' | run ed -s ed-nul-lines | hex)"
	check "$tag-ed-nul-global-v" "$(printf 'no\000hit\n' | hex)" "$(printf 'v/foo/p\nQ\n' | run ed -s ed-nul-lines | hex)"
	check "$tag-ed-nul-global-s" "$(printf 'bar\000Z\nno\000hit\na\000\000Z\n' | hex)" "$(printf 'g/foo/s/foo/Z/\n,p\nQ\n' | run ed -s ed-nul-lines | hex)"
	check "$tag-ed-nul-global-d" "$(printf 'no\000hit\n' | hex)" "$(printf 'g/foo/d\n,p\nQ\n' | run ed -s ed-nul-lines | hex)"
	check "$tag-ed-nul-G" "$(printf 'bar\000foo\na\000\000foo\nbar\000Z\nno\000hit\na\000\000Z\n' | hex)" "$(printf 'G/foo/\ns/foo/Z/\n&\n,p\nQ\n' | run ed -s ed-nul-lines | hex)"

	# Random files with NULs, long lines, and with/without trailing newline.
	check "$tag-ed-nul-random-roundtrip" ok "$(/usr/bin/python3 - "$BIN/ed" <<'PY'
import os, random, subprocess, sys

ed = sys.argv[1]
rng = random.Random(20261227)

for case in range(12):
    lines = []
    nlines = rng.randint(1, 20)
    for idx in range(nlines):
        if idx == 0 and case % 3 == 0:
            length = rng.randint(4096, 12000)
        else:
            length = rng.randint(0, 128)
        buf = bytearray()
        for _ in range(length):
            r = rng.randrange(16)
            if r == 0:
                buf.append(0)
            else:
                b = rng.randrange(1, 256)
                if b == 10:
                    b = 65
                buf.append(b)
        lines.append(bytes(buf))
    trailing_nl = (case % 2 == 0)
    data = b"\n".join(lines) + (b"\n" if trailing_nl else b"")
    inp = "ed-rand-%d.in" % case
    out = "ed-rand-%d.out" % case
    with open(inp, "wb") as f:
        f.write(data)
    proc = subprocess.run(
        [ed, inp],
        input=("w %s\nq\n" % out).encode("ascii"),
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        check=False,
    )
    if proc.returncode != 0:
        print("FAIL rc=%d case=%d" % (proc.returncode, case))
        sys.exit(0)
    expected = data if trailing_nl else (data + b"\n")
    want_counts = ("%d\n%d\n" % (len(data), len(expected))).encode("ascii")
    if proc.stdout != want_counts:
        print("FAIL counts case=%d want=%r got=%r" % (case, want_counts, proc.stdout))
        sys.exit(0)
    with open(out, "rb") as f:
        got = f.read()
    if got != expected:
        print("FAIL bytes case=%d len_want=%d len_got=%d" % (case, len(expected), len(got)))
        sys.exit(0)
print("ok")
PY
)"
}
check_ed_nul utf8
check utf8-ed-nul-mb-search "$(hex <nul-utf8)" "$(printf '/é/p\nQ\n' | run ed -s nul-utf8 | hex)"
check utf8-ed-nul-mb-sub "$(printf '漢\000X\n' | hex)" "$(printf '1s/é/X/\n1p\nQ\n' | run ed -s nul-utf8 | hex)"

# The C locale has one byte to a character.
export LC_ALL=C
check_grep_nul c
check_sed_nul c
check_awk_match_nul c
check_awk_rs_nul c
check_ed_nul c
check c-awk-match-nul-mb "$(printf '5 5 6|5 6 あい|5 3 あ|8 3 い' | hex)" "$(run awk '{r=match($0,/(あ)(い)/,a); printf "%d %d %d|%d %d %s|%d %d %s|%d %d %s", r, RSTART, RLENGTH, a[0,"start"], a[0,"length"], a[0], a[1,"start"], a[1,"length"], a[1], a[2,"start"], a[2,"length"], a[2]}' awk-nul-utf8 | hex)"
check c-sed-dot XXXXX "$(echo '漢é' | run sed 's/./X/g')"
check c-grep-w '漢a' "$(echo '漢a' | run grep -w a)"
check c-grep-w-after 'a漢' "$(echo 'a漢' | run grep -w a)"
check c-sed-bad-byte 'caf? X b' "$(run sed 's/foo/X/' l1 | tr '\351' '?')"

# awk counts bytes there.
check c-awk-length-substr-index "$(printf '10 \201\202 7\n' | hex)" "$(chars 'print length("あいうx"), substr("あいうx",2,2), index("あいうx","う")' | hex)"
check c-awk-match '7 7 3' "$(chars 'r = match("あいうx",/う/); print r, RSTART, RLENGTH')"
check c-awk-substr-before-start "$(printf '\343\201 あいう\n' | hex)" "$(chars 'print substr("あいう",0,2), substr("あいう",-1)' | hex)"
check c-awk-width-precision "$(printf '[あ][あ][\343\201]' | hex)" "$(chars 'printf "[%3s][%-3s][%.2s]", "あ", "あ", "あいう"' | hex)"
check c-awk-c "$(printf '\346B\351\000' | hex)" "$(chars 'printf "%c%c%c%c", "漢字", 12354, 233, 256' | hex)"
check c-awk-c-width "$(printf '[  \343][    \343]' | hex)" "$(chars 'printf "[%3c][%5.1s]", "あ", "あい"' | hex)"
check c-awk-c-codes "$(printf ',\000\377' | hex)" "$(chars 'printf "%c%c%c", 300, 1114112, -1' | hex)"
check c-awk-case "$(printf '\303\251A\303\237 \303\211a\304\200\n' | hex)" "$(chars 'print toupper("éaß"), tolower("ÉAĀ")' | hex)"
check c-awk-fs-empty "$(printf '6 6 \201 \201\n' | hex)" "$(echo 'あい' | run awk 'BEGIN{FS=""} {print split("あい",a,""), NF, a[2], $2}' | hex)"
check c-awk-match-groups '5 3 2 6 い' "$(chars 'match("xあいy",/(あ)(い)/,m); print m[2,"start"], m[2,"length"], m[0,"start"], m[0,"length"], m[2]')"
check c-awk-bad-byte-count '5 3' "$(chars 's = "a\377い"; print length(s), index(s,"い")')"
check c-awk-index-inside 3 "$(chars 'print index("aあ","\201")')"
check c-awk-length-record '6 6 6' "$(echo 'あい' | run awk '{print length, length(), length($0)}')"

# An end typed at a terminal is forgotten when awk closes its standard input.
tty='BEGIN{while ((getline l < "-") > 0) print "1", l; close("-"); while ((getline l < "-") > 0) print "2", l}'
check awk-tty-end '1 a|2 b|exit 0' "$(timeout 40 /usr/bin/python3 -I "$ROOT/tests/text-regex-tools-host-awk-tty.py" "$BIN/awk" "$tty")"

# A sanitizer report on any program's stderr is a failure too (see stderr.log).
check sanitizer-reports 0 "$(grep -E -c 'runtime error|AddressSanitizer' "$WORK/stderr.log")"

if [ "$bad" != 0 ]; then
	echo "text-regex-tools-host-test: FAIL ($bad of $all differ)"
	exit 1
fi
echo "text-regex-tools-host-test: PASS ($all cases)"
