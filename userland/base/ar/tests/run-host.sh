#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Builds the ar command with the host compiler and the sanitizers, runs the
# tests of its modifiers, and prints one result line.
#
# usage: sh run-host.sh
#
# The fixture is assembled by the zcc assembler built under build/zcc/bin of
# the checkout (built with "make PLATFORM=x86_64 toolchain-zcc" when it is
# missing).  TMPDIR names the directory of the build products (default:
# build/tmp of the checkout).
#

set -u

script_dir=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$script_dir/../../../.." && pwd)
work=${TMPDIR:-$root/build/tmp}/ar-tests
rm -rf "$work"
mkdir -p "$work/cli"

fail() {
	echo "ar-tests: FAIL ($1)"
	exit 1
}

# Finds the assembler of the fixture.
zcc=$root/build/zcc/bin
if [ ! -x "$zcc/as" ]; then
	(cd "$root" && make PLATFORM=x86_64 toolchain-zcc) > "$work/tools.log" 2>&1 ||
		fail "building the zcc host tools, see $work/tools.log"
fi
"$zcc/as" -o "$work/x.o" "$script_dir/fixtures/x.s" || fail "assembling the fixture"

# Builds the command.
cflags="-std=c11 -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -Wall -Wextra -Werror -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -I $root -include $root/tests/host-getprogname.h"
common=$root/userland/base/common
gcc $cflags -o "$work/ar" "$root/userland/base/ar/main.c" \
	"$root/userland/base/cc/lib/zc_args.c" "$common/archive.c" \
	"$common/archive_index.c" "$common/elf_symbols.c" "$common/command.c" || fail "building ar"
ar=$work/ar
cli=$work/cli
checks=0
skipped=0

step() {
	checks=$((checks + 1))
}

# field ARCHIVE OFFSET LENGTH: the bytes of the archive at the offset.
field() {
	dd if="$1" bs=1 skip="$2" count="$3" 2> /dev/null
}

# header ARCHIVE: the 60 bytes of the header of the first member behind the
# symbol index.  The index comes first, after the 8 bytes of the magic; its
# size is the 10 digits at byte 48 of its header and the next header starts
# at an even offset.
header() {
	index_size=$(field "$1" 56 10 | tr -d ' ')
	next=$((8 + 60 + index_size + index_size % 2))
	field "$1" "$next" 60
}

# be32 ARCHIVE OFFSET: the big-endian number of 4 bytes at the offset.
be32() {
	set -- $(field "$1" "$2" 4 | od -An -tu1)
	echo $(( ($1 << 24) + ($2 << 16) + ($3 << 8) + $4 ))
}

# index_ok ARCHIVE: every offset of the symbol index, which comes first, names
# the header of a member that is not an index or a name table.
index_ok() {
	count=$(be32 "$1" 68)
	i=0
	while [ "$i" -lt "$count" ]; do
		off=$(be32 "$1" $((72 + i * 4)))
		[ "$(field "$1" $((off + 58)) 2 | od -An -c | tr -d ' ')" = '`\n' ] || return 1
		[ "$(field "$1" "$off" 2)" != "//" ] || return 1
		[ "$(field "$1" "$off" 16)" != "/               " ] || return 1
		i=$((i + 1))
	done
}

# is_gnu TOOL: the tool is a GNU binutils program (not the zcc one or LLVM's).
is_gnu() {
	command -v "$1" > /dev/null 2>&1 && "$1" --version 2> /dev/null | grep GNU > /dev/null
}

# skip WHAT: reports a check that was not run, and counts it.
skip() {
	skipped=$((skipped + 1))
	echo "ar-tests: skipped $1"
}

cd "$cli" || fail "entering the work directory"
cp "$work/x.o" x.o
chmod 600 x.o
touch -d @1234567890 x.o
file_uid=$(id -u)
file_gid=$(id -g)

# rcD writes the time 0, the owner 0:0 and the mode 644 in the header.
step
"$ar" rcD d.a x.o || fail "ar rcD ran"
h=$(header d.a)
[ "$(echo "$h" | cut -c17-28)" = "0           " ] || fail "rcD mtime is 0 (is '$(echo "$h" | cut -c17-28)')"
[ "$(echo "$h" | cut -c29-34)" = "0     " ] || fail "rcD uid is 0 (is '$(echo "$h" | cut -c29-34)')"
[ "$(echo "$h" | cut -c35-40)" = "0     " ] || fail "rcD gid is 0 (is '$(echo "$h" | cut -c35-40)')"
[ "$(echo "$h" | cut -c41-48)" = "644     " ] || fail "rcD mode is 644 (is '$(echo "$h" | cut -c41-48)')"

# Without a modifier the archive is the same bytes as with D.
step
"$ar" rc n.a x.o || fail "ar rc ran"
cmp n.a d.a > /dev/null || fail "the default archive is the one of rcD"

# rcU keeps the time, the owner and the mode of the file.
step
"$ar" rcU u.a x.o || fail "ar rcU ran"
h=$(header u.a)
[ "$(echo "$h" | cut -c17-28)" = "1234567890  " ] || fail "rcU mtime is the file's (is '$(echo "$h" | cut -c17-28)')"
[ "$(echo "$h" | cut -c29-34 | tr -d ' ')" = "$file_uid" ] || fail "rcU uid is the file's"
[ "$(echo "$h" | cut -c35-40 | tr -d ' ')" = "$file_gid" ] || fail "rcU gid is the file's"
[ "$(echo "$h" | cut -c41-48)" = "600     " ] || fail "rcU mode is 600 (is '$(echo "$h" | cut -c41-48)')"

# The last of D and U wins.
step
"$ar" rcUD ud.a x.o || fail "ar rcUD ran"
cmp ud.a d.a > /dev/null || fail "rcUD is rcD"
"$ar" rcDU du.a x.o || fail "ar rcDU ran"
cmp du.a u.a > /dev/null || fail "rcDU is rcU"

# Two archives made at different times are the same bytes.
step
touch -d @1000000000 x.o
"$ar" rcs t1.a x.o || fail "first ar rcs ran"
touch -d @1700000000 x.o
"$ar" rcs t2.a x.o || fail "second ar rcs ran"
cmp t1.a t2.a > /dev/null || fail "two rcs archives of different times are the same"

# The index of rcs is there, and U keeps the time next to it.
step
"$ar" rcsU s.a x.o || fail "ar rcsU ran"
[ "$(field s.a 8 1)" = "/" ] || fail "rcsU writes the symbol index first"
h=$(header s.a)
[ "$(echo "$h" | cut -c17-28)" = "1700000000  " ] || fail "rcsU keeps the member's time (is '$(echo "$h" | cut -c17-28)')"

# s with the default makes an existing U archive deterministic again.
step
"$ar" s u.a || fail "ar s ran"
h=$(header u.a)
[ "$(echo "$h" | cut -c17-28)" = "0           " ] || fail "s makes the time 0"

# The members stay readable: t lists the name, tv keeps the long form.
step
"$ar" t t1.a > t.out || fail "ar t ran"
[ "$(cat t.out)" = "x.o" ] || fail "ar t lists x.o"
"$ar" tv d.a > tv.out || fail "ar tv ran"
set -- $(cat tv.out)
[ "$1" = "rw-------" ] || [ "$1" = "rw-r--r--" ] || fail "ar tv prints the mode (is $1)"
[ "$2" = "0/0" ] || fail "ar tv prints the owner of rcD as 0/0 (is $2)"
[ "$#" -eq 8 ] && [ "$8" = "x.o" ] || fail "ar tv prints the one line form (is '$*')"

# The members come back with the bytes they had.
step
mkdir ex
(cd ex && "$ar" x ../d.a) || fail "ar x ran"
cmp ex/x.o x.o > /dev/null || fail "the extracted member is the object"

# The options may be given as one word (with or without the dash) or as
# separate words, and then the first operand is the archive.
step
printf 'one\n' > m1.txt
printf 'two\n' > m2.txt
printf 'three\n' > m3.txt
"$ar" rc k1.a m1.txt m2.txt || fail "ar rc ran"
"$ar" -rc k2.a m1.txt m2.txt || fail "ar -rc ran"
"$ar" -r -c k3.a m1.txt m2.txt 2> k3.err || fail "ar -r -c ran"
[ ! -s k3.err ] || fail "ar -r -c warns about creating (is '$(cat k3.err)')"
[ ! -e ./-c ] || fail "ar -r -c made an archive named -c"
cmp k1.a k2.a > /dev/null || fail "ar -rc is ar rc"
cmp k1.a k3.a > /dev/null || fail "ar -r -c is ar rc"
"$ar" -c -r k4.a m1.txt m2.txt || fail "ar -c -r ran"
cmp k1.a k4.a > /dev/null || fail "ar -c -r is ar rc"

# An archive created with no member operand is written as an empty
# archive (the build makes the empty libm.a and its kin this way), and an
# existing archive is left as it is.
step
"$ar" rcsD empty.a || fail "ar rcsD with no member ran"
[ "$(head -c 8 empty.a)" = '!<arch>' ] || fail "ar rcsD with no member writes an archive"
"$ar" t empty.a > empty.t || fail "ar t of the empty archive ran"
[ ! -s empty.t ] || fail "the empty archive lists a member (is '$(cat empty.t)')"
cp k1.a kept.a
"$ar" rc kept.a || fail "ar rc of an existing archive with no member ran"
cmp k1.a kept.a > /dev/null || fail "ar rc with no member changed an existing archive"

# Three words, and the verbose form names the added members.
step
"$ar" -r -c -v k5.a m1.txt m2.txt > k5.out || fail "ar -r -c -v ran"
cmp k1.a k5.a > /dev/null || fail "ar -r -c -v is ar rc"
printf 'a - m1.txt\na - m2.txt\n' > k5.expected
cmp k5.out k5.expected > /dev/null || fail "ar -r -c -v lists the added members (is '$(cat k5.out)')"

# Append without a check.
step
"$ar" -q -c k6.a m1.txt || fail "ar -q -c ran"
"$ar" -q -c k6.a m2.txt || fail "ar -q -c ran the second time"
printf 'm1.txt\nm2.txt\n' > k6.expected
"$ar" -t k6.a | cmp - k6.expected > /dev/null || fail "ar -q -c appends the members in order"

# Table of contents and print.
step
"$ar" -t k1.a | cmp - k6.expected > /dev/null || fail "ar -t lists the members"
"$ar" -p k1.a m2.txt | cmp - m2.txt > /dev/null || fail "ar -p writes the member"
printf 'one\ntwo\n' > p.expected
"$ar" -p k1.a | cmp - p.expected > /dev/null || fail "ar -p writes every member"

# Delete.
step
cp k1.a k7.a
"$ar" -d k7.a m1.txt || fail "ar -d ran"
printf 'm2.txt\n' > k7.expected
"$ar" -t k7.a | cmp - k7.expected > /dev/null || fail "ar -d removes the member"

# Move after a position: the position is the first operand, then the archive.
step
"$ar" -r -c k8.a m1.txt m2.txt m3.txt || fail "ar -r -c of three members ran"
"$ar" -m -a m3.txt k8.a m1.txt || fail "ar -m -a ran"
printf 'm2.txt\nm3.txt\nm1.txt\n' > k8.expected
"$ar" -t k8.a | cmp - k8.expected > /dev/null || fail "ar -m -a moves m1.txt behind m3.txt"
"$ar" -m -b m2.txt k8.a m1.txt || fail "ar -m -b ran"
printf 'm1.txt\nm2.txt\nm3.txt\n' > k8b.expected
"$ar" -t k8.a | cmp - k8b.expected > /dev/null || fail "ar -m -b moves m1.txt before m2.txt"
"$ar" -r -c -a m1.txt k8.a m4.txt 2> /dev/null && fail "ar -r -a of a missing file succeeds"
printf 'four\n' > m4.txt
"$ar" -r -a m1.txt k8.a m4.txt || fail "ar -r -a ran"
printf 'm1.txt\nm4.txt\nm2.txt\nm3.txt\n' > k8c.expected
"$ar" -t k8.a | cmp - k8c.expected > /dev/null || fail "ar -r -a adds m4.txt behind m1.txt"

# The end of the options: -- lets an archive name start with a dash.
step
"$ar" -r -c -- ./-z.a m1.txt || fail "ar -r -c -- ran"
[ -s ./-z.a ] || fail "ar -r -c -- made the archive"
printf 'm1.txt\n' > z.expected
"$ar" -t -- ./-z.a | cmp - z.expected > /dev/null || fail "ar -t -- lists the member"

# An argument @file stands for the arguments in the file: operands, the
# operation, a name with a space in it, and files named by files.
step
cp m1.txt 'm 5.txt'
printf 'm1.txt\nm2.txt\n' > list.rsp
"$ar" rc r1.a @list.rsp || fail "ar rc with a response file ran"
cmp k1.a r1.a > /dev/null || fail "ar rc @file is ar rc with the names in the file"
printf 'rc r2.a @list.rsp' > whole.rsp
"$ar" @whole.rsp || fail "ar with the whole command in a response file ran"
cmp k1.a r2.a > /dev/null || fail "ar @file reads the operation from the file"
printf '"m 5.txt" m\\ 5.txt' > quoted.rsp
"$ar" -r -c -- r3.a @quoted.rsp || fail "ar with quoted names in a response file ran"
printf 'm 5.txt\nm 5.txt\n' > r3.expected
"$ar" t r3.a | cmp - r3.expected > /dev/null || fail "ar @file reads the names with a space"

# A response file that is not there is the name of a member, and one that names
# itself or is a directory is an error that makes nothing.
step
"$ar" rc r4.a @none.rsp 2> r4.err && fail "ar rc of a missing @file succeeds"
grep '@none.rsp' r4.err > /dev/null || fail "ar names the missing @file (is '$(cat r4.err)')"
printf '@self.rsp' > self.rsp
"$ar" rc r5.a @self.rsp 2> r5.err && fail "ar rc of a file that names itself succeeds"
grep 'response files' r5.err > /dev/null || fail "ar says that the response files are too many (is '$(cat r5.err)')"
"$ar" rc r5.a @. 2> r6.err && fail "ar rc of a directory succeeds"
grep 'response file' r6.err > /dev/null || fail "ar says that the directory is no response file (is '$(cat r6.err)')"
[ ! -e r5.a ] || fail "a response file that is refused made an archive"

# Mixed operations and unknown options are usage errors.
step
"$ar" -r -t k1.a > /dev/null 2>&1 && fail "ar -r -t succeeds"
"$ar" -r -Z k9.a m1.txt > /dev/null 2>&1 && fail "ar -r -Z succeeds"
[ ! -e k9.a ] || fail "a usage error made an archive"

# A name longer than 15 bytes goes in the "//" name table, not in front of the
# member, and the member header holds its offset.  The checks with a GNU tool
# are skipped, and reported, when the host has none.
step
cp x.o long_member_name_of_x.o
cp x.o s.o
"$ar" rcs long.a s.o long_member_name_of_x.o || fail "ar rcs of a long name ran"
if grep -a '#1/' long.a > /dev/null; then fail "a long name is not written in the BSD form"; fi
[ "$(field long.a 8 1)" = "/" ] || fail "the symbol index is first"
index_size=$(field long.a 56 10 | tr -d ' ')
next=$((8 + 60 + index_size + index_size % 2))
[ "$(field long.a "$next" 2)" = "//" ] || fail "the name table follows the index"
table_size=$(field long.a $((next + 48)) 10 | tr -d ' ')
[ "$table_size" = 25 ] || fail "the name table holds the one long name and its end (is $table_size)"
[ "$(field long.a $((next + 60)) 24)" = "long_member_name_of_x.o/" ] || fail "the name table holds the name"
printf 's.o\nlong_member_name_of_x.o\n' > long.expected
"$ar" t long.a | cmp - long.expected > /dev/null || fail "ar t lists the long name"
index_ok long.a || fail "an offset of the index names no member header"

# GNU ar and nm read it, and the offsets of the index are right.
if is_gnu ar && is_gnu nm; then
	step
	ar t long.a | cmp - long.expected > /dev/null || fail "GNU ar lists the long name"
	nm -s long.a > long.nm 2>&1 || fail "GNU nm reads the archive"
	grep 'f in long_member_name_of_x.o' long.nm > /dev/null || fail "GNU nm finds f in the member with the long name"
	grep 'f in s.o' long.nm > /dev/null || fail "GNU nm finds f in the member before it"
else
	skip "the GNU ar and nm check (no GNU ar or nm)"
fi

echo "ar-tests: PASS ($checks checks, $skipped skipped)"
exit 0
