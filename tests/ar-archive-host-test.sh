#!/bin/sh
# Host test of the ar, nm and strip archive handling.
#
#   sh tests/ar-archive-host-test.sh [WORKDIR]
#
# Builds ar, nm and strip for the host from $TREE (default: this tree), makes
# archives with ar and with GNU ar and llvm-ar, and checks them with GNU ar,
# GNU nm, GNU ld, llvm-nm and llvm-strip.  Needs ar, nm, ld, llvm-ar, llvm-nm,
# llvm-strip, cc and /usr/bin/python3 on the host.  Nothing is removed: without
# a WORKDIR a new directory is made under build/tmp, and its path is printed.
# A WORKDIR must be one that holds no result of an earlier run.
#
# Prints PASS or FAIL per check and exits 1 if one failed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
CC=${CC:-cc}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/ar-archive.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
TMPDIR=$WORK
export TMPDIR
TZ=UTC
export TZ
B=$TREE/userland/base
FLAGS="-std=gnu11 -O1 -g -Wall -Wextra -Werror -I$TREE -I$ROOT -D_GNU_SOURCE -include $ROOT/tests/host-getprogname.h"

FAILED=0
check() {
	# check NAME COMMAND...: runs the command, PASS if it exits 0.
	name=$1
	shift
	if "$@" >"$WORK/check.out" 2>&1; then
		echo "PASS: $name"
	else
		echo "FAIL: $name"
		sed 's/^/    /' "$WORK/check.out"
		FAILED=1
	fi
}

# Builds the three programs under test.
$CC $FLAGS -include time.h -o "$WORK/zar" "$B/ar/main.c" \
    "$B/cc/lib/zc_args.c" "$B/common/archive.c" "$B/common/archive_index.c" "$B/common/command.c" \
    "$B/common/elf_symbols.c" >"$WORK/build.log" 2>&1 &&
$CC $FLAGS -o "$WORK/znm" "$B/nm/main.c" "$B/common/archive.c" "$B/common/command.c" \
    "$B/common/elf_symbols.c" >>"$WORK/build.log" 2>&1 &&
$CC $FLAGS -o "$WORK/zstrip" "$B/strip/main.c" "$B/common/archive.c" \
    "$B/common/archive_index.c" "$B/common/elf_strip.c" \
    "$B/common/elf_symbols.c" >>"$WORK/build.log" 2>&1 || {
	echo "BUILD FAILED"
	cat "$WORK/build.log"
	exit 1
}
ZAR=$WORK/zar
ZNM=$WORK/znm
ZSTRIP=$WORK/zstrip

S=$WORK/s
mkdir "$S"
cd "$S" || exit 1
echo 'int a_sym(void) { return 1; }' >a.c
echo 'int b_sym(void) { return 2; }' >b.c
echo 'int c_sym(void) { return 3; }' >c.c
echo 'int a_sym(void); int b_sym(void); int c_sym(void); int main(void) { return a_sym() + b_sym() + c_sym() - 6; }' >m.c
$CC -g -c a.c -o short.o
$CC -g -c b.c -o another_quite_long_name.o
$CC -g -c c.c -o even_long_name_xx_.o
$CC -c m.c -o m.o
echo hello >plain_text_file_with_long_name.txt
MEMBERS="short.o another_quite_long_name.o even_long_name_xx_.o plain_text_file_with_long_name.txt"
OBJECTS="short.o another_quite_long_name.o even_long_name_xx_.o"

# member_offsets ARCHIVE: fails if a member's contents start at an odd offset.
cat >"$WORK/offsets.py" <<'PYEOF'
import sys
data = open(sys.argv[1], "rb").read()
if data[:8] != b"!<arch>\n":
    sys.exit("not an archive")
pos = 8
while pos < len(data):
    header = data[pos:pos + 60]
    if len(header) != 60 or header[58:60] != b"`\n":
        sys.exit("bad header at %d" % pos)
    size = int(header[48:58])
    start = pos + 60
    if header[:3] == b"#1/":
        start += int(header[3:16])
    if start % 2:
        sys.exit("contents of the member at %d start at odd offset %d" %
                 (pos, start))
    pos += 60 + size + (size & 1)
PYEOF
member_offsets() {
	/usr/bin/python3 -I "$WORK/offsets.py" "$1"
}

# list_equals ARCHIVE NAMES...: GNU ar t lists exactly the names.
list_equals() {
	archive=$1
	shift
	want=$(printf '%s\n' "$@" | sort)
	have=$(ar t "$archive" | sort)
	[ "$want" = "$have" ] || {
		echo "wanted: $want"
		echo "listed: $have"
		return 1
	}
}

# index_has ARCHIVE: GNU nm -s finds the index and the symbols.
index_has() {
	nm -s "$1" | grep -q 'Archive index' &&
	    nm -s "$1" | grep -q 'a_sym in short.o' &&
	    nm -s "$1" | grep -q 'b_sym in another_quite_long_name.o'
}

# llvm_clean ARCHIVE: llvm-nm reads the archive without an error.
llvm_clean() {
	llvm-nm "$1" >"$WORK/llvm-nm.out" 2>"$WORK/llvm-nm.err" || return 1
	[ ! -s "$WORK/llvm-nm.err" ] || {
		cat "$WORK/llvm-nm.err"
		return 1
	}
}

# strip_ok ARCHIVE: llvm-strip rewrites a copy without an error.
strip_ok() {
	cp "$1" "$WORK/strip-copy.a" || return 1
	llvm-strip -g "$WORK/strip-copy.a"
}

# links_and_runs ARCHIVE: GNU ld links m.o against the archive, and it runs.
links_and_runs() {
	$CC m.o "$1" -o "$WORK/linked" && "$WORK/linked"
}

# extract_matches ARCHIVE: x gives back the original files.
extract_matches() {
	rm -rf "$WORK/x"
	mkdir "$WORK/x"
	(cd "$WORK/x" && "$ZAR" x "$S/$1") || return 1
	for f in $MEMBERS; do
		cmp "$WORK/x/$f" "$f" || return 1
	done
}

# 1. Archives made by ar.
$ZAR rcs z.a $MEMBERS
check "ar: GNU ar lists all members" list_equals z.a $MEMBERS
check "ar: contents start at even offsets" member_offsets z.a
check "ar: GNU nm reads the index" index_has z.a
check "ar: llvm-nm reads without error" llvm_clean z.a
$ZAR rcs zo.a $OBJECTS
check "ar: llvm-strip reads without error" strip_ok zo.a
printf '%s\n' $MEMBERS | sort >"$WORK/sorted.expect"
check "ar: llvm-ar lists all members" sh -c "llvm-ar t z.a | sort | cmp - '$WORK/sorted.expect'"
check "ar: GNU ld links and the program runs" links_and_runs z.a
check "ar: x gives back the files" extract_matches z.a
printf hello >odd_size_text_member_.txt
$ZAR rcs o.a odd_size_text_member_.txt $OBJECTS
check "ar: index offsets after an odd-sized member with an odd-length name" links_and_runs o.a
check "ar: GNU ar x gives back the files" sh -c "mkdir '$WORK/gx' && cd '$WORK/gx' && ar x '$S/z.a' && cmp another_quite_long_name.o '$S/another_quite_long_name.o' && cmp plain_text_file_with_long_name.txt '$S/plain_text_file_with_long_name.txt'"

# 2. Changes by ar keep the members, the index and the offsets.
cp z.a d.a
$ZAR d d.a short.o
check "ar d: GNU ar lists the rest" list_equals d.a another_quite_long_name.o \
    even_long_name_xx_.o plain_text_file_with_long_name.txt
check "ar d: contents start at even offsets" member_offsets d.a
check "ar d: llvm-nm reads without error" llvm_clean d.a

cp z.a r.a
echo 'int b_sym(void) { return 22; }' >b.c
$CC -g -c b.c -o another_quite_long_name.o
$ZAR r r.a another_quite_long_name.o
check "ar r: GNU ar lists all members" list_equals r.a $MEMBERS
check "ar r: contents start at even offsets" member_offsets r.a
check "ar r: GNU nm reads the index" index_has r.a
check "ar r: llvm-nm reads without error" llvm_clean r.a

cp d.a q.a
$ZAR q q.a short.o
check "ar q: GNU ar lists all members" list_equals q.a $MEMBERS
check "ar q: contents start at even offsets" member_offsets q.a
$ZAR s q.a
check "ar s: GNU nm reads the index" index_has q.a
check "ar s: llvm-nm reads without error" llvm_clean q.a
check "ar s: GNU ld links and the program runs" links_and_runs q.a

# 3. Archives made by GNU ar and llvm-ar are read, and changed without loss.
ar rcs g.a $MEMBERS
ar rcS gs.a $MEMBERS
llvm-ar --format=bsd rcs b.a $MEMBERS
SYM64_THRESHOLD=0 llvm-ar rcs sym64.a $OBJECTS
for a in g.a gs.a b.a; do
	check "$a: ar t lists all members" sh -c "'$ZAR' t $a | sort | cmp - '$WORK/sorted.expect'"
	check "$a: x gives back the files" extract_matches $a
	cp $a "$a.d"
	$ZAR d "$a.d" short.o
	check "$a: after ar d GNU ar lists the rest" list_equals "$a.d" \
	    another_quite_long_name.o even_long_name_xx_.o \
	    plain_text_file_with_long_name.txt
	cp $a "$a.q"
	$ZAR q "$a.q" m.o
	check "$a: after ar q GNU ar lists all members" list_equals "$a.q" $MEMBERS m.o
	cp $a "$a.s"
	$ZAR s "$a.s"
	check "$a: after ar s the index is there" index_has "$a.s"
done
printf '%s\n' $OBJECTS | sort >"$WORK/sorted-objects.expect"
check "sym64: ar t lists the members" sh -c "'$ZAR' t sym64.a | sort | cmp - '$WORK/sorted-objects.expect'"
cp sym64.a sym64.d.a
$ZAR d sym64.d.a short.o
check "sym64: after ar d GNU ar lists the rest" list_equals sym64.d.a \
    another_quite_long_name.o even_long_name_xx_.o

# 4. strip keeps the index of an archive with 64-bit offsets.
cp sym64.a sym64.s.a
$ZSTRIP sym64.s.a
check "strip: the index of a /SYM64/ archive stays" index_has sym64.s.a
check "strip: the members stay" list_equals sym64.s.a $OBJECTS
cp z.a z.s.a
$ZSTRIP z.s.a
check "strip: the index stays" index_has z.s.a
check "strip: contents start at even offsets" member_offsets z.s.a

# 5. nm names the member in an error, with both parentheses.
check "nm: the error names the member in parentheses" sh -c "
	'$ZNM' z.a 2>&1 | grep -q 'z.a(plain_text_file_with_long_name.txt): '"

# 6. ar -tv gives the date in the POSIX form.
check "ar tv: month day time year" sh -c "
	'$ZAR' tv z.a | grep -E '^[-rwx]{9} [0-9]+/[0-9]+ +[0-9]+ [A-Z][a-z]{2} [ 0-9][0-9] [0-9]{2}:[0-9]{2} [0-9]{4} short\\.o\$'"

if [ "$FAILED" -ne 0 ]; then
	echo "FAILED"
	exit 1
fi
echo "ALL PASS"
