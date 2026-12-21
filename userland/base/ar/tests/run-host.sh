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
cflags="-std=c11 -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -Wall -Wextra -Werror -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -I $root"
common=$root/userland/base/common
gcc $cflags -o "$work/ar" "$root/userland/base/ar/main.c" "$common/archive.c" \
	"$common/archive_index.c" "$common/elf_symbols.c" || fail "building ar"
ar=$work/ar
cli=$work/cli
checks=0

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

echo "ar-tests: PASS ($checks checks)"
exit 0
