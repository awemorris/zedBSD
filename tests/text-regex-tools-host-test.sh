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
# test with.  Each differing case is printed; the last line is
# `text-regex-tools-host-test: PASS` or a failure.  Exits 2 if it cannot build.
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
INCLUDES="-D_GNU_SOURCE -I$WORK/inc -I$ROOT -I$ROOT/include -idirafter $ROOT/include/libc"
RENAME="-Dmbrtowc=zed_mbrtowc -Dmbtowc=zed_mbtowc"
REGEX_SOURCES=${REGEX_SOURCES:-src/libc/regex/regcomp.c src/libc/regex/regexec.c src/libc/regex/regerror.c src/libc/regex/tre-mem.c}
REGEX=
for source in $REGEX_SOURCES; do
	REGEX="$REGEX $ROOT/$source"
done

$CC $SAN $INCLUDES -c "$ROOT/tests/text-regex-tools-host-shim.c" -o "$WORK/shim.o" || exit 2
for program in sed awk grep ed; do
	$CC -std=c11 $SAN $INCLUDES $RENAME "$ROOT"/userland/base/$program/*.c "$ROOT/userland/base/common/command.c" "$ROOT/userland/base/common/multibyte.c" $REGEX "$WORK/shim.o" -o "$BIN/$program" -lm || exit 2
done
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

# The C locale has one byte to a character.
export LC_ALL=C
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
