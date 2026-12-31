#!/bin/sh
# Host test of what tar and pax do with a member or a file they cannot handle
# (the others are still handled, and the end tells of the failure), and of the
# names files are archived under.
#
#   sh tests/tar-failures-host-test.sh [WORKDIR]
#
# Builds the pax program for the host from this tree under ASan and UBSan and
# runs it by the names tar and pax in WORKDIR (default: a new directory under
# build/tmp, whose path is printed).  SRC_PAX names another directory of the
# source to test.  Nothing of WORKDIR is removed.
#
# Prints PASS or FAIL per check and exits 1 if one failed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SOURCE=${SRC_PAX:-$ROOT/userland/base/pax}
CC=${CC:-cc}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/tar-failures.XXXXXX")}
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

# The same program with reads and flushes that can be made to fail.
mkdir -p "$WORK/failing"
$CC -std=c11 -D_DEFAULT_SOURCE -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all -I"$ROOT" \
    -c "$ROOT/tests/tar-failures-host-stdio.c" -o "$WORK/failing/stdio.o" >"$WORK/build.log" 2>&1 &&
$CC -std=c11 -D_DEFAULT_SOURCE -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all -I"$ROOT" \
    -Dfread=pax_test_fread -Dferror=pax_test_ferror -Dfflush=pax_test_fflush \
    -Dfchownat=pax_test_fchownat \
    "$SOURCE"/*.c "$ROOT/userland/base/common/multibyte.c" "$WORK/failing/stdio.o" -o "$WORK/failing/pax" >>"$WORK/build.log" 2>&1 || {
	echo "BUILD FAILED"
	cat "$WORK/build.log"
	exit 1
}
cp "$WORK/failing/pax" "$WORK/failing/tar"
FAILING=$WORK/failing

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

# run PROGRAM ARGUMENT...: runs it, and prints its status and the lines on its
# standard error, each ended by a |; its standard output goes to the file out.
run() {
	status=0
	"$@" >out 2>err </dev/null || status=$?
	echo "$status: $(tr '\n' '|' <err)"
}

cd "$WORK/run" || exit 1
mkdir -p src/d src/l
echo a >src/a
echo x >src/d/x
echo v >src/l/v
echo z >src/z
# A body of several pieces of the copy, which does not end with a block.
awk 'BEGIN { for (i = 0; i < 9000; i++) print "line " i }' >src/big
"$TAR" -c -f all.tar -C src a big d l z
(cd src && "$PAX" -w -x cpio -f ../all.cpio a big d l z)

# A member whose place a directory with a file in it takes is reported, and
# the ones after it are extracted.
for kind in tar cpio; do
	for name in a big; do
		mkdir -p "x-$name-$kind/$name/kept"
		report "pax -r $kind: no place for $name" "1: pax: extract $name: Directory not empty|" \
		    "$(cd "x-$name-$kind" && run "$PAX" -r -f ../all.$kind)"
		report "pax -r $kind: the others, not $name" "$name/kept x v z" \
		    "$(cd "x-$name-$kind" && echo "$name"/* $(cat d/x l/v z))"
	done
done
mkdir -p x-tar/a/kept
report "tar -x: no place for a" "2: tar: extract a: Directory not empty|" "$(run "$TAR" -x -f all.tar -C x-tar)"
report "tar -x: the others" "x v z" "$(cd x-tar && echo $(cat d/x l/v z))"

# Nothing is extracted through a symbolic link, and the archive is not to blame.
mkdir -p linked outside
ln -s ../outside linked/d
"$TAR" -c -f under.tar -C src d/x z
report "tar -x: a link among the directories" "2: tar: extract d/x: Too many levels of symbolic links|" \
    "$(run "$TAR" -x -f under.tar -C linked)"
report "tar -x: nothing behind the link" "z ." "$(cat linked/z) $(cd outside && find .)"

mkdir -p filed
echo d >filed/d
report "tar -x: a file among the directories" "2: tar: extract d/x: Not a directory|" \
    "$(run "$TAR" -x -f under.tar -C filed)"

# A file that cannot be written whole is not left behind, nor is its
# descriptor open, and the next one is written.
mkdir -p many short
for number in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24; do
	cp src/big many/$number
done
cp src/z many/z
"$TAR" -c -f many.tar -C many 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 z
report "tar -x: files too large" "2: 24" \
    "$( (trap '' XFSZ; ulimit -f 8; ulimit -n 20; run "$TAR" -x -f many.tar -C short >/dev/null
	echo "$status: $(grep -c ': File too large$' err)"))"
report "tar -x: the file after them" "z z" "$(cd short && echo * $(cat z))"
mkdir -p over
echo old >over/1
report "tar -x: a file too large leaves the one that was there" "1 z old" \
    "$( (trap '' XFSZ; ulimit -f 8; run "$TAR" -x -f many.tar -C over 1 z >/dev/null)
	cd over && echo * $(cat 1))"
report "tar -x: over a file, and over a link without following it" "0: z x old" \
    "$(mkdir -p onto/d && echo old >onto/z && echo old >onto/target && ln -s ../target onto/d/x &&
	run "$TAR" -x -f all.tar -C onto d z)$(cd onto && echo $(cat z d/x target))"
if [ -c /dev/full ]; then
	status=0
	"$TAR" -x -O -f all.tar big >/dev/full 2>err || status=$?
	report "tar -x -O: a body that cannot be written" "2: tar: write big: No space left on device|" \
	    "$status: $(tr '\n' '|' <err)"

	# Neither are the names, or a small body, lost without a word.
	mkdir -p full
	for arguments in "-t -f all.tar" "-t -v -f all.tar" "-x -v -f all.tar -C full" "-x -O -f all.tar a" "-c -v -f new.tar -C src a"; do
		status=0
		"$TAR" $arguments >/dev/full 2>err || status=$?
		report "tar $arguments: standard output is full" "2: tar: write standard output: No space left on device" \
		    "$status: $(cat err)"
	done
	report "tar -x -v: the files are extracted" "z" "$(cat full/z)"
	status=0
	"$PAX" -f all.tar >/dev/full 2>err || status=$?
	report "pax: standard output is full" "1: pax: write standard output: No space left on device" "$status: $(cat err)"

	# A list longer than the buffer of the stream fails before its end.
	for number in $(seq 1 400); do
		echo "src/../src/a"
	done >names
	"$TAR" -c -f long.tar -T names
	status=0
	"$TAR" -t -f long.tar >/dev/full 2>err || status=$?
	report "tar -t: a long list" "2: 1" "$status: $(wc -l <err | tr -d ' ')"
	status=0
	"$TAR" -c -f - -C src a >/dev/full 2>err || status=$?
	report "tar -c: the archive is reported once" "2: tar: could not finish archive: No space left on device" \
	    "$status: $(cat err)"
fi

# An archive that ends inside a body has no next member.
head -c 60000 all.tar >cut.tar
report "tar -x -O: a body cut short" "2: tar: cut.tar: the archive is damaged or cut short|" "$(run "$TAR" -x -O -f cut.tar big)"
mkdir -p cut
report "tar -x: a cut archive" "2: tar: cut.tar: the archive is damaged or cut short|" \
    "$(run "$TAR" -x -f cut.tar -C cut)"
report "tar -x: the file before the cut" "a" "$(ls cut)"
report "pax -r: a cut archive" "1: pax: archive read failed|" \
    "$(cd cut && run "$PAX" -r -f ../cut.tar)"
report "tar -x: an archive that cannot be read" "2: tar: extract big: Input/output error|tar: ../all.tar: the archive is damaged or cut short|" \
    "$(cd cut && PAX_TEST_READ_LIMIT=40000 && export PAX_TEST_READ_LIMIT && run "$FAILING/tar" -x -f ../all.tar big)"

# A copy goes on after a file it has no place for.
mkdir -p copy/a/kept
report "pax -rw: no place for a" "1: pax: extract a: Directory not empty|" \
    "$(cd src && run "$PAX" -rw a z ../copy)"
report "pax -rw: the other" "z" "$(cat copy/z)"

# names OPERAND...: the names of the archive tar makes of the operands in src.
names() {
	(cd src && "$TAR" -c -f ../names.tar "$@" 2>../names.err) && echo $("$TAR" -t -f names.tar | LC_ALL=C sort)
}

# The slashes after an operand are not a part of the names.
report "names: d/" "d d/x" "$(names d/)"
report "names: ./d///" "d d/x" "$(names ./d///)"
report "names: a slash in the middle" "d//x" "$(names d//x)"
report "names: ./" ". ./v" "$(names -C l ./)"
ln -s d src/link
report "names: a link with a slash is the directory" "link link/x" "$(names link/)"
report "pax -w: d/" "d d/x" "$(cd src && "$PAX" -w d/ | "$PAX" | LC_ALL=C sort | tr '\n' ' ' | sed 's/ $//')"
report "pax -w -x cpio: d/" "d d/x" "$(cd src && "$PAX" -w -x cpio d/ | "$PAX" | LC_ALL=C sort | tr '\n' ' ' | sed 's/ $//')"
report "pax -w -s: d/" "e d/x" "$(cd src && "$PAX" -w -s ',^d$,e,' d/ | "$PAX" | tr '\n' ' ' | sed 's/ $//')"

# What is up to the last .. of an operand is not stored, so that it can be
# extracted; a name that only looks like .. is.
report "names: ../src/d" "src/d src/d/x" "$(names ../src/d)"
report "names: d/../a" "a" "$(names d/../a)"
report "names: ../../run/src//d/" "run/src//d run/src//d/x" "$(names ../../run/src//d/)"
report "names: d/..//./l" "l l/v" "$(names d/..//./l)"
mkdir -p deep/inner
report "names: .." ". ./inner" "$(names -C ../deep/inner ..)"
echo dots >src/..a
echo dots >src/a..
report "names: ..a" "..a a.. ..a" "$(names ..a) $(names a..) $(names ./..a)"
ln src/a src/hard
names ../src/a d/../hard >/dev/null
report "names: a hard link to a name with .." "src/a" "$("$TAR" -t -v -f names.tar | sed -n 's/.* link to //p')"
mkdir -p hard
report "-x: the hard link" "0: a a" "$(run "$TAR" -x -f names.tar -C hard)$(echo $(cat hard/src/a hard/hard))"
mkdir -p up
note="names are stored without everything up to their last ..|"
report "pax -rw ../src/d" "0: pax: ${note}x" \
    "$(cd deep/inner && run "$PAX" -rw ../../src/d ../../up)$(cat up/src/d/x)"
report "-c ../src/d d/../a: said once" "0: tar: $note" "$(cd src && run "$TAR" -c -f ../names.tar ../src/d d/../a)"
report "-r ../src/d" "0: tar: $note" "$(cd src && run "$TAR" -r -f ../names.tar ../src/d)"
report "pax -w ../src/d" "0: pax: $note" "$(cd src && run "$PAX" -w -f ../names.tar ../src/d)"
report "-c ./..a a..: nothing to say" "0: " "$(cd src && run "$TAR" -c -f ../names.tar ./..a a..)"
echo ./../src/a >list
report "-c -T with .." "0: tar: $note" "$(cd src && run "$TAR" -c -f ../names.tar -T ../list)"

# Two names of one file can come to be the same name; the file is not lost.
mkdir -p twice/inner
echo one >twice/inner/f
ln twice/inner/f twice/f
for operands in "f ../f" "f ./f" "f .//f"; do
	label=$(echo "$operands" | tr ' /' '__')
	mkdir -p "twice-$label" "copied-$label"
	(cd twice/inner && "$TAR" -c -f ../../twice.tar $operands 2>/dev/null)
	report "-x: a file twice, $operands" "0: one" "$(run "$TAR" -x -f twice.tar -C "twice-$label")$(cat "twice-$label/f")"
	report "pax -rw: a file twice, $operands" "0 one" \
	    "$(cd twice/inner && "$PAX" -rw $operands "../../copied-$label" 2>/dev/null; echo $?) $(cat "copied-$label/f")"
done
mkdir -p found
(cd twice && find . | "$TAR" -c -f ../found.tar -T -)
report "-x: a tree with the names of find" "0: one one" "$(run "$TAR" -x -f found.tar -C found)$(echo $(cat found/f found/inner/f))"

# The target of a hard link is looked for like a name: not through a link,
# and without making a directory.  A wrong one leaves the file there is.
mkdir -p outside made
echo secret >outside/s
/usr/bin/python3 -I "$ROOT/tests/tar-failures-host-archive.py" made

# A link the archive itself makes is not extracted through either: the files
# under what it leads to stay as they were, and what follows is extracted.
for program in tar pax; do
	mkdir -p "$program-in/behind" "$program-in/here"
	echo old >"$program-in/behind/old"
	if [ "$program" = tar ]; then
		(cd "$program-in/here" && "$TAR" -x -f ../../made/behind.tar 2>/dev/null)
	else
		(cd "$program-in/here" && "$PAX" -r -f ../../made/behind.tar 2>/dev/null)
	fi
	report "$program: members behind a link of the same archive" "old old ../behind after" \
	    "$(cd "$program-in" && echo $(ls behind) $(cat behind/old) $(readlink here/d) $(cat here/after))"
done

for case in "through got Too many levels of symbolic links" "missing old No such file or directory" \
    "below old Not a directory" "directory old Operation not permitted" "newdir old No such file or directory"; do
	kind=${case%% *}
	reason=${case#* }
	name=${reason%% *}
	reason=${reason#* }
	for program in tar pax; do
		mkdir -p "link-$kind-$program"
		echo old >"link-$kind-$program/$name"
		status=2
		[ "$program" = pax ] && status=1
		report "$program: a hard link, $kind" "$status: $program: hard link $name: $reason|old after no" \
		    "$(cd "link-$kind-$program" && if [ "$program" = tar ]; then run "$TAR" -x -f ../made/$kind.tar; else run "$PAX" -r -f ../made/$kind.tar; fi)$(cd "link-$kind-$program" && cat "$name" after | tr '\n' ' ')$([ -e "link-$kind-$program/new" ] && echo yes || echo no)"
	done
done
report "nothing outside was linked" "1" "$(stat -c %h outside/s)"
mkdir -p link-self
report "a hard link of a directory to itself is there already" "0: t after" \
    "$(run "$TAR" -x -f made/self.tar -C link-self)$(ls -d link-self/t | cut -d / -f 2) $(cat link-self/after)"
mkdir -p link-last
report "a hard link to a symbolic link is of the link itself" "0: ../outside/s 1" \
    "$(run "$TAR" -x -f made/last.tar -C link-last)$(readlink link-last/hard) $(stat -c %h outside/s)"

# The metadata a directory gets at the end does not go through a link that has
# taken its place, or that of one above it, since then.  A hard link that is
# refused takes no place: the directories stay and have their metadata.
for kind in gone-symlink gone-link gone-slash; do
	above=../outside
	owners=
	[ "$kind" = gone-link ] && above= && owners="owner a/b 0 0"
	for program in tar pax; do
		mkdir -p "$kind-$program/outside/b" "$kind-$program/in"
		chmod 700 "$kind-$program/outside" "$kind-$program/outside/b"
		touch -d @1000 "$kind-$program/outside/b" "$kind-$program/outside"
		status=2
		[ "$program" = pax ] && status=1
		[ "$kind" = gone-slash ] && status=0
		report "$program: $kind: the status" "$status after" \
		    "$(cd "$kind-$program/in" && if [ "$program" = tar ]; then "$TAR" -x -p -f ../../made/$kind.tar; else "$PAX" -r -p p -f ../../made/$kind.tar; fi 2>../err; echo $? $(cat after))"
		report "$program: $kind: outside" "700 1000 700 1000 <$above>" \
		    "$(echo $(stat -c '%a %Y' "$kind-$program/outside" "$kind-$program/outside/b") "<$(readlink "$kind-$program/in/a")>")"
	done
	mkdir -p "$kind-owner/outside/b" "$kind-owner/in"
	report "pax -p e: $kind: no owner outside" "$owners" \
	    "$(cd "$kind-owner/in" && "$FAILING/pax" -r -p e -f ../../made/$kind.tar 2>&1 | grep '^owner a/')"
done
report "pax -p e: the owner of a directory" "owner t 0 0" \
    "$(mkdir -p owned && cd owned && "$FAILING/pax" -r -p e -f ../made/directory.tar t 2>&1)"

# A directory the archive has twice, as an archive that was added to does, has
# the metadata of the later member, however the name is written; those in it
# have theirs before it does.
for number in 0 1 2 3; do
	for program in tar pax; do
		mkdir -p "again-$number-$program"
		report "$program: a directory twice, $number" "0 500 200 750 70 755 300 700 60" \
		    "$(cd "again-$number-$program" && if [ "$program" = tar ]; then "$TAR" -x -p -f ../made/again-$number.tar; else "$PAX" -r -p p -f ../made/again-$number.tar; fi; echo $? $(stat -c '%a %Y' d d/x p p/d))"
	done
done

# A size no file can have ends the archive, as there is no next member to be
# found; an empty one is that of the header.
damaged="tar: corrupt extended header|tar: ../made/SIZE.tar: the archive is damaged or cut short|"
mkdir -p sizes
for size in size-max size-sign size-over size-negative size-word; do
	expected=$(echo "$damaged" | sed "s/SIZE/$size/")
	report "-t: $size" "2: $expected" "$(cd sizes && run "$TAR" -t -f ../made/$size.tar)$(cat sizes/out)"
	report "-x: $size" "2: $expected" "$(cd sizes && run "$TAR" -x -f ../made/$size.tar)$(ls sizes | grep -v '^out$\|^err$')"
done
for size in size-empty size-good; do
	report "-t: $size" "0: sized after" "$(run "$TAR" -t -f made/$size.tar)$(echo $(cat out))"
	report "-x -O: $size" "0: body after" "$(run "$TAR" -x -O -f made/$size.tar)$(echo $(cat out))"
done

# A member with a long name that cannot be extracted leaves nothing of its
# extended header to the next one.
long=$(printf 'l%.0s' $(seq 150))
for kind in long gnulong; do
	mkdir -p "after-$kind/$long/kept"
	report "-x: after a long name, $kind" "2: tar: extract $long: Directory not empty|after 0" \
	    "$(run "$TAR" -x -f made/$kind.tar -C "after-$kind")$(cat "after-$kind/after") $(stat -c %Y "after-$kind/after")"
done

# A file that cannot be opened is left out with its extended header: the next
# member keeps its own name.
long=$(printf 'n%.0s' $(seq 120))
mkdir -p kept shut
echo shut >"shut/$long"
echo next >shut/next
chmod 0 "shut/$long"
if [ ! -r "shut/$long" ]; then
	report "-c: a long name that cannot be read" "2: tar: open $long: Permission denied|next" \
	    "$(cd shut && run "$TAR" -c -f ../kept.tar "$long" next)$("$TAR" -t -f kept.tar)"
	report "pax -w: a long name that cannot be read" "1: pax: open $long: Permission denied|next" \
	    "$(cd shut && run "$PAX" -w -x pax -f ../kept.tar "$long" next)$("$TAR" -t -f kept.tar)"
	report "pax -rw: a long name that cannot be read" "1: pax: open $long: Permission denied|next" \
	    "$(cd shut && run "$PAX" -rw "$long" next ../kept)$(ls kept)"
fi
chmod 600 "shut/$long"

# A file that ends early, or that cannot be read to its end, is made up with
# zeros, so that the next member stands where the header says.  The archive
# goes to a pipe that is full long before the end of the file, which is cut
# before more is read.
mkdir -p cut
echo next >cut/next
for format in "tar 2" "pax 1" "cpio 1"; do
	status=${format#* }
	format=${format% *}
	head -c 2000000 /dev/zero | tr '\0' s >cut/shrunk
	(
		cd cut || exit 1
		case $format in
		tar) "$TAR" -c -f - shrunk next ;;
		*) "$PAX" -w -x "$format" shrunk next ;;
		esac
		echo $? >../status
	) 2>err | { head -c 76 && truncate -s 500000 cut/shrunk && cat; } >cut.$format
	program=pax
	[ "$format" = tar ] && program=tar
	report "$format: a file that shrinks" \
	    "$status $program: shrunk: the file shrank by 1500000 bytes, which are zeros in the archive" "$(cat status) $(cat err)"
	report "$format: the archive of it" "next shrunk 500000 s, 1500000 zeros, next" \
	    "$(echo $("$TAR" -t -f cut.$format | sort)) $("$TAR" -x -O -f cut.$format shrunk | tr -d '\0' | wc -c) s, $("$TAR" -x -O -f cut.$format shrunk | tr -d s | wc -c) zeros, $("$TAR" -x -O -f cut.$format next)"
done
size=$(wc -c <src/big)
for program in tar pax; do
	status=2
	[ "$program" = pax ] && status=1
	report "$program: a file that cannot be read to its end" "$status: $program: read big: Input/output error|a big 49998" \
	    "$(cd src && PAX_TEST_READ_LIMIT=50000 && export PAX_TEST_READ_LIMIT &&
	    if [ $program = tar ]; then run "$FAILING/tar" -c -f ../cut.tar a big; else run "$FAILING/pax" -w -f ../cut.tar a big; fi)$(echo $("$TAR" -t -f cut.tar | sort)) $("$TAR" -x -O -f cut.tar big | tr -d '\0' | wc -c)"
	report "$program: the size of it" "$size" "$("$TAR" -x -O -f cut.tar big | wc -c)"
done
mkdir -p stopped
report "pax -rw: a copy that cannot be read back" "1: pax: archive read failed|" \
    "$(cd src && PAX_TEST_READ_LIMIT=$size && export PAX_TEST_READ_LIMIT && run "$FAILING/pax" -rw big ../stopped)"
yes a | head -n 5000 >list
(cd src && "$TAR" -c -f ../many.tar -T ../list)
report "-t: standard output is not written whole" "tar: standard output was not written whole 2" \
    "$(echo $(PAX_TEST_FLUSH=1 "$FAILING/tar" -t -f many.tar 2>&1 >/dev/full; echo $?))"

# The records of more files than there are lists of them: the first name of
# each file, the times of the members, and the sources of a copy with -l.
mkdir -p crowd/one crowd/two crowded
(cd crowd/one && seq 1 5000 | xargs touch -d @1000)
(cd crowd/one && seq 1 5000 | xargs ln -t ../two)
touch -d @2000 crowd/one/77
"$TAR" -c -f crowd.tar crowd
report "-c: every second name is a link to the first" "5000" \
    "$("$TAR" -t -v -f crowd.tar | sed -n 's,.* crowd/\([a-z]*\)/\([0-9]*\) link to crowd/\([a-z]*\)/\2$,\1 \3,p' | grep -c 'one two\|two one')"
report "-w -a -u: nothing is newer" "0:  1" "$(run "$PAX" -w -a -u -f crowd.tar crowd/one/1) $("$TAR" -t -f crowd.tar | grep -c '^crowd/one/1$')"
touch -d @3000 crowd/one/77
report "-w -a -u: the newer file" "2 crowd/one/77 crowd/two/77" \
    "$("$PAX" -w -a -u -f crowd.tar crowd/one crowd/two; echo $("$TAR" -t -f crowd.tar | grep '^crowd/.*/77$' | sort | uniq -c | sed 's/^ *//' | grep '^2') | sed 's/ 2 / /')"
report "pax -rw -l: every file is its source" "10000" \
    "$("$PAX" -rw -l crowd crowded; find crowded -type f -links 4 | wc -l | tr -d ' ')"

# --no-recursion holds for the operands after it, until --recursion.
report "--no-recursion: every operand" "a d l" "$(names --no-recursion a d l)"
report "--no-recursion: after an operand" "d d/x l" "$(names d --no-recursion l)"
report "--recursion after it" "d l l/v" "$(names --no-recursion d --recursion l)"
report "--no-recursion: before -C" ". d" "$(names --no-recursion d -C l .)"
(cd src && find d l | LC_ALL=C sort) >list
report "--no-recursion: a list" "d d/x l l/v" "$(names --no-recursion -T ../list)"
report "a list without it" "d d/x d/x l l/v l/v" "$(names -T ../list)"
report "--no-recursion: after the last file" "2: tar: --no-recursion must come before the files it is for|" \
    "$(run "$TAR" -c -f late.tar -C src d --no-recursion)"
report "--no-recursion: only a directory to change to after it" "2: tar: --no-recursion must come before the files it is for|" \
    "$(run "$TAR" -c -f late.tar -C src d --no-recursion -C l)"
report "--no-recursion: no archive was made" "no" "$([ -e late.tar ] && echo yes || echo no)"
(cd src && "$TAR" -c -f ../added.tar a && "$TAR" -r -f ../added.tar --no-recursion d)
report "-r --no-recursion" "a d" "$(echo $("$TAR" -t -f added.tar))"
report "-t --no-recursion" "a d" "$(echo $("$TAR" -t -f all.tar --no-recursion a d))"
mkdir -p alone
report "-x --no-recursion" "0: d" "$(run "$TAR" -x -f all.tar -C alone --no-recursion d)$(cd alone && find d)"
report "-t --no-recursion without a pattern" "a big d d/x l l/v z" "$(echo $("$TAR" -t --no-recursion -f all.tar | LC_ALL=C sort))"
report "-t --no-recursion after a pattern" "2: tar: --no-recursion must come before every pattern|" \
    "$(run "$TAR" -t -f all.tar d --no-recursion l)"
report "--no-recursion=x" "2" "$("$TAR" -t -f all.tar --no-recursion=x >/dev/null 2>&1; echo $?)"

# A message names a file as it is written, without a second slash.
mkdir -p closed/d
chmod 0 closed/d
if [ ! -r closed/d ]; then
	report "a message: closed/" "2: tar: open directory closed/d: Permission denied|" "$(run "$TAR" -c -f names.tar closed/)"
fi
chmod 700 closed/d

echo "----"
if [ "$FAILED" -eq 0 ]; then
	echo "RESULT: PASS"
else
	echo "RESULT: FAIL"
fi
exit "$FAILED"
