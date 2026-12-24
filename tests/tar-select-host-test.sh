#!/bin/sh
# Host test of the names that select members when tar and pax list or extract
# an archive: what they are compared with, and what is said of a name that no
# member has.
#
#   sh tests/tar-select-host-test.sh [WORKDIR]
#
# Builds the pax program for the host from this tree under ASan and UBSan and
# runs it by the names tar and pax in WORKDIR (default: a new directory under
# build/tmp, whose path is printed).  When the host has GNU tar, its exit
# status and the names it reports are compared where the two are meant to
# agree.  SRC_PAX names another directory of the source to test.  Nothing of
# WORKDIR is removed.
#
# Prints PASS or FAIL per check and exits 1 if one failed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SOURCE=${SRC_PAX:-$ROOT/userland/base/pax}
CC=${CC:-cc}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/tar-select.XXXXXX")}
mkdir -p "$WORK/bin" "$WORK/run"
echo "work directory: $WORK"
TMPDIR=$WORK
export TMPDIR

$CC -std=c11 -D_DEFAULT_SOURCE -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all -I"$ROOT" \
    "$SOURCE"/*.c "$ROOT/userland/base/common/multibyte.c" -o "$WORK/bin/pax" >"$WORK/build.log" 2>&1 || {
	echo "BUILD FAILED"
	cat "$WORK/build.log"
	exit 1
}
cp "$WORK/bin/pax" "$WORK/bin/tar"
TAR=$WORK/bin/tar
PAX=$WORK/bin/pax
GNU=
case $(tar --version 2>/dev/null) in
*GNU*)
	GNU=tar
	;;
*)
	echo "NOTE: no GNU tar here: nothing is compared with it"
	;;
esac

FAILED=0
# report NAME EXPECTED GOT: PASS when the two are the same.
report() {
	if [ "$3" = "$2" ]; then
		echo "PASS: $1"
	else
		echo "FAIL: $1"
		echo "  expected: $2"
		echo "  got:      $3"
		FAILED=1
	fi
}

# run PROGRAM ARGUMENT...: runs it, and prints its status, the names on its
# standard output in sorted order, which that of the directories read into the
# archive may not be, and the lines on its standard error, each ended by a |.
run() {
	status=0
	"$@" >out 2>err </dev/null || status=$?
	echo "$status: $(LC_ALL=C sort out | tr '\n' ' ')$(tr '\n' '|' <err)"
}

# same NAME ARGUMENT...: GNU tar ends the same way and reports the same names.
same() {
	label=$1
	shift
	[ -n "$GNU" ] || return 0
	ours=$(run "$TAR" "$@" >/dev/null; echo "$status $(grep 'Not found' err)")
	theirs=$(run "$GNU" "$@" >/dev/null; echo "$status $(grep 'Not found' err)")
	report "GNU tar: $label" "$theirs" "$ours"
}

cd "$WORK/run" || exit 1
mkdir -p d/sub e
for file in a b c.c d/x d/sub/y e/z; do
	echo "$file" >"$file"
done
"$TAR" -c -f all.tar a b c.c d e

# --strip-components changes the name a member is given, not the one that
# selects it.
mkdir -p s1 s2 s3
report "strip: the archive's name selects" "0: x " \
    "$(run "$TAR" -x -v -f all.tar -C s1 --strip-components=1 d/x)"
report "strip: under the shorter name" "x" "$(ls s1)"
report "strip: a directory selects" "0: sub sub/y x " \
    "$(run "$TAR" -x -v -f all.tar -C s2 --strip-components=1 d)"
report "strip: no name" "0: sub sub/y x z " \
    "$(run "$TAR" -x -v -f all.tar -C s3 --strip-components=1)"
report "strip: -t" "0: y " "$(run "$TAR" -t -f all.tar --strip-components=2 d/sub/y)"

# A name no member has is reported, the others are listed, and tar ends with 2.
report "-t: no such name" "2: tar: nosuch: Not found in archive|" "$(run "$TAR" -t -f all.tar nosuch)"
report "-t: some names" "2: a b tar: nosuch: Not found in archive|tar: zz: Not found in archive|" \
    "$(run "$TAR" -t -f all.tar a nosuch b zz)"
report "-t: every name" "0: a e e/z " "$(run "$TAR" -t -f all.tar a e/)"
report "-t: no name" "0: a b c.c d d/sub d/sub/y d/x e e/z " "$(run "$TAR" -t -f all.tar | sed 's,/ , ,g')"
report "-t: a pattern that matches" "0: c.c " "$(run "$TAR" -t -f all.tar '*.c')"
report "-t: a pattern that matches nothing" "2: tar: *.h: Not found in archive|" "$(run "$TAR" -t -f all.tar '*.h')"
report "-t: a name twice" "0: a " "$(run "$TAR" -t -f all.tar a a)"
report "-t: a name under one given before" "0: e e/z " "$(run "$TAR" -t -f all.tar e e/z)"
"$TAR" -c -f under.tar d/x
report "-t: a directory the archive only has names under" "0: d/x " "$(run "$TAR" -t -f under.tar d)"
report "-t: the beginning of a name" "2: tar: c: Not found in archive|" "$(run "$TAR" -t -f all.tar c)"
printf 'b\nnosuch\n' >list
report "-t: a name in a list" "2: b tar: nosuch: Not found in archive|" "$(run "$TAR" -t -f all.tar -T list)"
mkdir -p x1 x2
report "-x: some names" "2: tar: nosuch: Not found in archive|" \
    "$(run "$TAR" -x -f all.tar -C x1 a nosuch b)"
report "-x: the others are extracted" "a b" "$(cd x1 && echo *)"
report "-x: a name that --strip-components drops" "0: " \
    "$(run "$TAR" -x -f all.tar -C x2 --strip-components=1 a)"
report "-x: a name that is only left after --strip-components" "2: tar: x: Not found in archive|" \
    "$(run "$TAR" -x -f all.tar -C x2 --strip-components=1 x)"
for name in nosuch ./a /a d/sub d/s '*.h'; do
	same "-t $name" -t -f all.tar a "$name" e
done

# An archive cut short may have held the name.
head -c 1100 all.tar >cut.tar
report "a damaged archive" "2: a tar: cut.tar: the archive is damaged or cut short|" \
    "$(run "$TAR" -t -f cut.tar a b)"

# pax says the same and ends with 1; what -c is given is not missing.
report "pax: some names" "1: a pax: nosuch: Not found in archive|" "$(run "$PAX" -f all.tar a nosuch)"
report "pax: a pattern that matches nothing" "1: pax: *.h: Not found in archive|" "$(run "$PAX" -f all.tar '*.h')"
report "pax: patterns" "0: a b c.c " "$(run "$PAX" -f all.tar '[ab]' 'c\.?')"
report "pax -c" "0: a b c.c " "$(run "$PAX" -c -f all.tar 'd*' 'e*' nosuch)"
report "pax -c of a directory" "0: a b c.c d d/x " "$(run "$PAX" -c -f all.tar d/sub e)"
report "pax -c -d of a directory" "0: a b c.c d d/sub/y d/x e/z " "$(run "$PAX" -c -d -f all.tar d/sub e)"
report "pax -n" "0: d/x e/z " "$(run "$PAX" -n -f all.tar d/x '*/z' '*z')"
report "pax -n: no such name" "1: a pax: nosuch: Not found in archive|" "$(run "$PAX" -n -f all.tar a nosuch)"
mkdir -p x3
touch x3/a
report "pax -r -u: a file that is newer than the member" "0: 0" \
    "$(cd x3 && run "$PAX" -r -u -f ../all.tar a)$(wc -c <x3/a | tr -d ' ')"
report "pax -r" "1: pax: nosuch: Not found in archive| b" \
    "$(cd x3 && run "$PAX" -r -f ../all.tar b nosuch) $(cat x3/b)"

# The name of a directory selects what lies under it, however it is written,
# in an archive that ends the names of directories with a slash too, which GNU
# tar makes; slash.tar is one, made here so that the test needs no GNU tar.
mkdir -p '[q]'
echo q >'[q]/w'
"$TAR" -c -f names.tar a c.c d e '[q]'
"$PAX" -w -d -s ',^d$,d/,' -s ',^d/sub$,d/sub/,' -s ',^e$,e/,' -s ',^.q.$,[q]/,' \
    -f slash.tar a c.c d d/sub d/sub/y d/x e e/z '[q]' '[q]/w'
report "the names of slash.tar" "0: [q]/ [q]/w a c.c d/ d/sub/ d/sub/y d/x e/ e/z " "$(run "$TAR" -t -f slash.tar)"
printf 'd/sub/\n' >lslash
for archive in names slash; do
	mark=
	[ "$archive" = slash ] && mark=/
	for name in d d/ d// '[d]' '[d]/' '[!abceq[]'; do
		report "$archive: tar $name" "0: d$mark d/sub$mark d/sub/y d/x " "$(run "$TAR" -t -f $archive.tar "$name")"
		report "$archive: pax $name" "0: d$mark d/sub$mark d/sub/y d/x " "$(run "$PAX" -f $archive.tar "$name")"
		report "$archive: pax -d $name" "0: d$mark " "$(run "$PAX" -d -f $archive.tar "$name")"
		report "$archive: pax -n $name" "0: d$mark d/sub$mark d/sub/y d/x " "$(run "$PAX" -n -f $archive.tar "$name")"
		report "$archive: pax -n -d $name" "0: d$mark " "$(run "$PAX" -n -d -f $archive.tar "$name")"
	done
	report "$archive: d/* is not d" "0: d/sub$mark d/sub/y d/x " "$(run "$TAR" -t -f $archive.tar 'd/*')"
	report "$archive: pax d/* is not d" "0: d/sub$mark d/sub/y d/x " "$(run "$PAX" -f $archive.tar 'd/*')"
	report "$archive: pax -d d/s?b/" "0: d/sub$mark " "$(run "$PAX" -d -f $archive.tar 'd/s?b/')"
	report "$archive: a pattern in the middle" "0: d/sub$mark d/sub/y " "$(run "$TAR" -t -f $archive.tar '?/s*b')"
	report "$archive: the end of a name" "2: tar: ub: Not found in archive|" "$(run "$TAR" -t -f $archive.tar ub)"
	report "$archive: a name with brackets" "0: [q]$mark [q]/w " "$(run "$TAR" -t -f $archive.tar '[q]/')"
	report "$archive: pax takes it for a pattern" "1: pax: [q]: Not found in archive|" "$(run "$PAX" -f $archive.tar '[q]')"
	report "$archive: pax -n selects one directory" "0: a c.c " "$(run "$PAX" -n -f $archive.tar '?' '*.c')"
	report "$archive: pax -n and a name with brackets" "0: [q]$mark [q]/w " "$(run "$PAX" -n -f $archive.tar '[[]q]')"
	report "$archive: -T and a slash" "0: d/sub$mark d/sub/y " "$(run "$TAR" -t -f $archive.tar -T lslash)"
	mkdir -p "y-$archive" "z-$archive" "w-$archive"
	report "$archive: -x --strip-components d/" "0:  sub/y x" \
	    "$(run "$TAR" -x -f $archive.tar -C "y-$archive" --strip-components=1 d/)$(cd "y-$archive" && echo '' */* x)"
	report "$archive: pax -r d/" "0: d/sub d/x d/sub/y" \
	    "$(cd "z-$archive" && run "$PAX" -r -f ../$archive.tar d/)$(cd "z-$archive" && echo d/* d/sub/*)"
	report "$archive: pax -r -d d" "0: d d/*" \
	    "$(cd "w-$archive" && run "$PAX" -r -d -f ../$archive.tar d)$(cd "w-$archive" && echo d d/*)"
done
cp slash.tar twice.tar
"$PAX" -w -d -a -s ',^d$,d/,' -f twice.tar d d/x
report "pax -n: a directory that is there twice" "0: d/ d/sub/ d/sub/y d/x d/x " "$(run "$PAX" -n -f twice.tar d)"
report "pax -n: a file that is there twice" "0: d/x " "$(run "$PAX" -n -f twice.tar d/x)"
report "pax -n: a directory the archive only has names under" "0: d/x " "$(run "$PAX" -n -f under.tar d)"
report "pax -d: a directory the archive only has names under" "1: pax: d: Not found in archive|" "$(run "$PAX" -d -f under.tar d)"
for archive in names slash; do
	for name in d/ '[d]/' '?' 'd/*' 'd/s*/' '*b' 'x'; do
		[ -n "$GNU" ] || continue
		report "GNU tar --wildcards: $archive $name" \
		    "$("$GNU" -t -f $archive.tar --wildcards "$name" 2>/dev/null)" "$("$TAR" -t -f $archive.tar "$name" 2>/dev/null)"
	done
done

# A name given more than once is found each time it was given, beside patterns
# that match the same members, and a name no member has is still reported.
report "a name twice and a pattern" "0: a c.c " "$(run "$TAR" -t -f all.tar a '[a]' a '*.c' a)"
report "a directory twice and a name under it" "0: d d/sub d/sub/y d/x " "$(run "$TAR" -t -f all.tar d d/x d)"
printf 'd\nd/x\nnosuch\n' >list3
report "-T: only the name that is missing" "2: d d/sub d/sub/y d/x tar: nosuch: Not found in archive|" \
    "$(run "$TAR" -t -f all.tar -T list3)"
report "pax -c: names twice and a pattern" "0: b d d/sub d/sub/y d/x e e/z " "$(run "$PAX" -c -f all.tar a a 'c*')"
report "pax -n: a name twice" "0: a " "$(run "$PAX" -n -f all.tar a a)"
report "pax -n: a name twice and a file that is there twice" "0: d/x d/x " "$(run "$PAX" -n -f twice.tar d/x d/x)"

# An empty pattern matches nothing.
report "-t: an empty name" "2: a tar: : Not found in archive|" "$(run "$TAR" -t -f all.tar a '')"
report "pax -c: an empty name leaves nothing out" "0: a b c.c d d/sub d/sub/y d/x e e/z " \
    "$(run "$PAX" -c -f all.tar '')"

# The slash is a directory above a name that begins with two of them.  These
# archives are only listed.
"$PAX" -w -s ',^a$,//a,' -f dslash.tar a b
report "the names of dslash.tar" "0: //a b " "$(run "$TAR" -t -f dslash.tar)"
report "-t: / and //a" "0: //a " "$(run "$TAR" -t -f dslash.tar /)"
report "-t: //" "0: //a " "$(run "$TAR" -t -f dslash.tar //)"
report "-t: [/] and //a" "0: //a " "$(run "$TAR" -t -f dslash.tar '[/]')"
report "-t: the whole //a" "0: //a " "$(run "$TAR" -t -f dslash.tar //a)"
report "-t: a is not //a" "2: tar: a: Not found in archive|" "$(run "$TAR" -t -f dslash.tar a)"
report "pax -d: / does not select //a" "1: pax: /: Not found in archive|" "$(run "$PAX" -d -f dslash.tar /)"

# Many names select exactly their members, whatever order they are given in.
mkdir -p many
awk 'BEGIN { for (i = 1; i <= 5000; i++) printf "many/f%05d\n", i }' >many.names
xargs touch <many.names
"$TAR" -c -f many.tar -T many.names
LC_ALL=C sort -r many.names >many.reversed
awk 'NR % 2 == 1' many.names >many.odd
awk 'NR % 2 == 0' many.names >many.even

# listed EXPECTED PROGRAM ARGUMENT...: PASS when the program succeeds, says
# nothing on standard error and lists the lines of the file EXPECTED.
listed() {
	wanted=$1
	shift
	status=0
	"$@" >out 2>err </dev/null || status=$?
	LC_ALL=C sort out >out.sorted
	differs=same
	cmp -s "$wanted" out.sorted || differs=differs
	echo "$status $differs $(wc -c <err | tr -d ' ')"
}

report "many names: -T" "0 same 0" "$(listed many.names "$TAR" -t -f many.tar -T many.reversed)"
report "many names: every other one" "0 same 0" "$(listed many.even "$TAR" -t -f many.tar -T many.even)"
report "many names: pax -c" "0 same 0" "$(listed many.odd "$PAX" -c -f many.tar $(cat many.even))"
report "many names: pax -n" "0 same 0" "$(listed many.names "$PAX" -n -f many.tar $(cat many.reversed))"
report "many names: pax -d" "0 same 0" "$(listed many.odd "$PAX" -d -f many.tar $(cat many.odd))"
cp many.even many.missing
echo nosuch >>many.missing
report "many names: one that is missing" "2: $(tr '\n' ' ' <many.even)tar: nosuch: Not found in archive|" \
    "$(run "$TAR" -t -f many.tar -T many.missing)"

echo "----"
if [ "$FAILED" -eq 0 ]; then
	echo "RESULT: PASS"
else
	echo "RESULT: FAIL"
fi
exit "$FAILED"
