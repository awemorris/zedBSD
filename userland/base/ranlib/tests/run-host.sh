#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Builds the ranlib command with the host compiler and the sanitizers, runs
# the tests, and prints one result line.
#
# usage: sh run-host.sh
#
# The fixtures are assembled by the zcc assembler and the program is linked
# by the zcc linker, both built under build/zcc/bin of the checkout (built
# with "make PLATFORM=x86_64 toolchain-zcc" when they are missing).  TMPDIR
# names the directory of the build products (default: build/tmp of the
# checkout).
#

set -u

script_dir=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$script_dir/../../../.." && pwd)
work=${TMPDIR:-$root/build/tmp}/ranlib-tests
rm -rf "$work"
mkdir -p "$work/cli"

fail() {
	echo "ranlib-tests: FAIL ($1)"
	exit 1
}

# Finds the tools of the fixtures.
zcc=$root/build/zcc/bin
if [ ! -x "$zcc/as" ] || [ ! -x "$zcc/ld" ] || [ ! -x "$zcc/nm" ] || [ ! -x "$zcc/ar" ]; then
	(cd "$root" && make PLATFORM=x86_64 toolchain-zcc) > "$work/tools.log" 2>&1 ||
		fail "building the zcc host tools, see $work/tools.log"
fi
for name in x y main; do
	"$zcc/as" -o "$work/$name.o" "$script_dir/fixtures/$name.s" || fail "assembling $name.s"
done

# Builds the command.
cflags="-std=c11 -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -Wall -Wextra -Werror -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -I $root"
common=$root/userland/base/common
gcc $cflags -o "$work/ranlib" "$root/userland/base/ranlib/main.c" "$common/archive.c" \
	"$common/archive_index.c" "$common/elf_symbols.c" || fail "building ranlib"
ranlib=$work/ranlib
cli=$work/cli
checks=0

step() {
	checks=$((checks + 1))
}

# field ARCHIVE OFFSET LENGTH: the bytes of the archive at the offset.
field() {
	dd if="$1" bs=1 skip="$2" count="$3" 2> /dev/null
}

# without_index ARCHIVE OUTPUT: the archive without its first member, the symbol index.
without_index() {
	index_size=$(field "$1" 56 10 | tr -d ' ')
	next=$((8 + 60 + index_size + index_size % 2))
	{
		printf '!<arch>\n'
		tail -c +$((next + 1)) "$1"
	} > "$2"
}

cd "$cli" || fail "entering the work directory"
cp "$work/x.o" x.o
cp "$work/y.o" y.o
cp "$work/main.o" main.o
touch -d @1234567890 x.o y.o

# An archive with no index, made by hand from the one ar writes.
"$zcc/ar" rc full.a x.o y.o || fail "making the archive"
without_index full.a bare.a
[ "$(field bare.a 8 4)" = "x.o/" ] || fail "the hand made archive starts with a member"

# ranlib writes the symbol index first: 3 symbols (f, g, h).
step
cp bare.a r.a
"$ranlib" r.a || fail "ranlib ran"
[ "$(field r.a 8 1)" = "/" ] || fail "the index member is first"
count=$(field r.a 68 4 | od -An -tu1 | tr -s ' ')
[ "$count" = " 0 0 0 3" ] || fail "the index counts 3 symbols (is '$count')"

# The names of the symbols follow the count and the 3 offsets: f, g and h, each ended by a zero byte.
step
names=$(field r.a 84 6 | od -An -tx1 | tr -s ' ')
[ "$names" = " 66 00 67 00 68 00" ] || fail "the index names f, g and h (is '$names')"

# The members are the same objects, listed in the same order.
step
"$zcc/ar" t r.a > r.list || fail "listing the indexed archive"
printf 'x.o\ny.o\n' > r.expected
cmp r.list r.expected > /dev/null || fail "the members are x.o and y.o"

# The indexed archive links: h comes from y.o and f, which h calls, from x.o.
step
"$zcc/ld" -static -o prog main.o r.a || fail "linking with the indexed archive"
"$zcc/nm" prog | grep ' T f$' > /dev/null || fail "f is in the program"
"$zcc/nm" prog | grep ' T h$' > /dev/null || fail "h is in the program"

# The default is deterministic: the same archive from members of other times.
step
touch -d @1000000000 x.o y.o
"$zcc/ar" rcU t1.a x.o y.o || fail "making the first archive"
touch -d @1700000000 x.o y.o
"$zcc/ar" rcU t2.a x.o y.o || fail "making the second archive"
"$ranlib" t1.a || fail "ranlib of the first archive"
"$ranlib" t2.a || fail "ranlib of the second archive"
cmp t1.a t2.a > /dev/null || fail "ranlib of archives of different times writes the same bytes"

# The first member has the time 0 and the mode 644.
step
index_size=$(field t1.a 56 10 | tr -d ' ')
next=$((8 + 60 + index_size + index_size % 2))
h=$(field t1.a "$next" 60)
[ "$(echo "$h" | cut -c17-28)" = "0           " ] || fail "the member's time is 0"
[ "$(echo "$h" | cut -c41-48)" = "644     " ] || fail "the member's mode is 644"

# -D is the default.
step
"$zcc/ar" rcU u.a x.o y.o || fail "making the archive for -D"
cp u.a u2.a
"$ranlib" -D u.a || fail "ranlib -D ran"
"$ranlib" u2.a || fail "ranlib ran"
cmp u.a u2.a > /dev/null || fail "-D is the default"

# -U keeps the time of the members.
step
touch -d @1700000000 x.o y.o
"$zcc/ar" rcU k.a x.o y.o || fail "making the archive for -U"
"$ranlib" -U k.a || fail "ranlib -U ran"
index_size=$(field k.a 56 10 | tr -d ' ')
next=$((8 + 60 + index_size + index_size % 2))
h=$(field k.a "$next" 60)
[ "$(echo "$h" | cut -c17-28)" = "1700000000  " ] || fail "-U keeps the time (is '$(echo "$h" | cut -c17-28)')"

# -t does nothing.
step
cp bare.a t.a
"$ranlib" -t t.a || fail "ranlib -t ran"
cmp t.a bare.a > /dev/null || fail "-t leaves the archive as it is"

# The archive keeps its permissions.
step
cp bare.a p.a
chmod 640 p.a
"$ranlib" p.a || fail "ranlib of the archive with permissions"
mode=$(stat -c %a p.a)
[ "$mode" = "640" ] || fail "the archive keeps its mode (is $mode)"

# Two operands are both indexed.
step
cp bare.a m1.a
cp bare.a m2.a
"$ranlib" m1.a m2.a || fail "ranlib of two archives"
[ "$(field m1.a 8 1)" = "/" ] || fail "the first archive is indexed"
[ "$(field m2.a 8 1)" = "/" ] || fail "the second archive is indexed"

# Indexing an indexed archive again changes nothing.
step
cp r.a again.a
"$ranlib" again.a || fail "ranlib of an indexed archive"
cmp again.a r.a > /dev/null || fail "a second ranlib writes the same bytes"

# A file that is not an archive, and a missing file, fail; the other operand is still done.
step
printf 'not an archive\n' > text.txt
cp bare.a ok.a
if "$ranlib" text.txt ok.a 2> text.err; then
	fail "a text file is refused"
fi
[ "$(field ok.a 8 1)" = "/" ] || fail "the operand after a failure is indexed"
if "$ranlib" no-such-file.a 2> missing.err; then
	fail "a missing file is refused"
fi
grep 'no-such-file.a' missing.err > /dev/null || fail "the message names the missing file"

# The usage errors have the usage status.
step
"$ranlib" 2> /dev/null
status=$?
[ "$status" -eq 2 ] || fail "no operand gives status 2 (is $status)"
"$ranlib" -x ok.a 2> /dev/null
status=$?
[ "$status" -eq 2 ] || fail "an unknown option gives status 2 (is $status)"

# Long member names are kept in the "//" name table, as GNU and LLVM do, and
# the index offsets count the table.  The checks with a host tool are skipped
# when the tool is missing.
have() {
	command -v "$1" > /dev/null 2>&1
}
cp x.o long_member_name_of_x.o
cp y.o long_member_name_of_y.o
cp main.o long_member_name_of_main.o
step
"$zcc/ar" rcs long.a long_member_name_of_x.o long_member_name_of_y.o || fail "making the long name archive"
if grep -a '#1/' long.a > /dev/null; then fail "the archive has no BSD long name"; fi
[ "$(field long.a 68 4 | od -An -tu1 | tr -s ' ')" = " 0 0 0 3" ] || fail "the long name archive has the index first"
printf 'long_member_name_of_x.o\nlong_member_name_of_y.o\n' > long.expected
"$zcc/ar" t long.a | cmp - long.expected > /dev/null || fail "zcc ar lists the long names"
if have ar; then
	ar t long.a | cmp - long.expected > /dev/null || fail "GNU ar lists the long names"
fi
if have nm && nm -s long.a > /dev/null 2>&1; then
	nm -s long.a > long.nm 2>&1 || fail "GNU nm reads the long name archive"
	grep 'f in long_member_name_of_x.o' long.nm > /dev/null || fail "GNU nm finds f in the right member"
	grep 'h in long_member_name_of_y.o' long.nm > /dev/null || fail "GNU nm finds h in the right member"
fi

# The host ranlib reads the archive of zcc and writes one that GNU ar reads.
step
if have ranlib && have ar; then
	cp long.a long-host.a
	ranlib long-host.a 2> long-host.err || fail "the host ranlib reads the zcc archive ($(cat long-host.err))"
	ar t long-host.a | cmp - long.expected > /dev/null || fail "GNU ar lists the archive after the host ranlib"
else
	echo "ranlib-tests: skipped the host ranlib check (no ar or ranlib)"
fi

# An archive of GNU ar goes through the ranlib of zcc, then the host ranlib and ar.
step
if have ar && have ranlib; then
	rm -f gnu.a
	ar rc gnu.a long_member_name_of_x.o long_member_name_of_y.o || fail "GNU ar made the archive"
	"$ranlib" gnu.a || fail "ranlib of the archive of GNU ar"
	ar t gnu.a | cmp - long.expected > /dev/null || fail "GNU ar lists the archive after the ranlib of zcc"
	cp gnu.a gnu-zcc.a
	if have nm && nm -s gnu.a > /dev/null 2>&1; then
		nm -s gnu.a > gnu.nm 2>&1 || fail "GNU nm reads the archive of the ranlib of zcc"
		grep 'f in long_member_name_of_x.o' gnu.nm > /dev/null || fail "the ranlib of zcc points f at the right member"
		grep 'h in long_member_name_of_y.o' gnu.nm > /dev/null || fail "the ranlib of zcc points h at the right member"
	fi
	ranlib gnu.a 2> gnu.err || fail "the host ranlib reads the archive of zcc ranlib ($(cat gnu.err))"
	ar t gnu.a | cmp - long.expected > /dev/null || fail "GNU ar lists the archive after both ranlibs"
else
	echo "ranlib-tests: skipped the GNU ar archive check (no ar or ranlib)"
fi

# The archive links with the host linkers.
step
if [ "$(uname -m)" = x86_64 ]; then
	if have ld; then
		ld -static -o long-gnu-ld main.o long.a || fail "GNU ld links the long name archive"
		[ ! -f gnu-zcc.a ] || ld -static -o gnu-gnu-ld main.o gnu-zcc.a || fail "GNU ld links the archive of the ranlib of zcc"
	else
		echo "ranlib-tests: skipped the GNU ld check (no ld)"
	fi
	if have ld.lld; then
		ld.lld -static -o long-lld main.o long.a || fail "ld.lld links the long name archive"
		[ ! -f gnu-zcc.a ] || ld.lld -static -o gnu-lld main.o gnu-zcc.a || fail "ld.lld links the archive of the ranlib of zcc"
	else
		echo "ranlib-tests: skipped the ld.lld check (no ld.lld)"
	fi
else
	echo "ranlib-tests: skipped the host linker checks (not x86_64)"
fi

echo "ranlib-tests: PASS ($checks checks)"
exit 0
