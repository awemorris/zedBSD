#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Builds the nm command with the host compiler and the sanitizers, runs the
# tests of its options, and prints one result line.
#
# usage: sh run-host.sh
#
# The fixture is assembled by the zcc assembler and the shared object is
# linked by the zcc linker, both built under build/zcc/bin of the checkout
# (built with "make PLATFORM=x86_64 toolchain-zcc" when they are missing).
# TMPDIR names the directory of the build products (default: build/tmp of the
# checkout).
#

set -u

script_dir=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$script_dir/../../../.." && pwd)
work=${TMPDIR:-$root/build/tmp}/nm-tests
rm -rf "$work"
mkdir -p "$work/cli"

fail() {
	echo "nm-tests: FAIL ($1)"
	exit 1
}

# Finds the tools of the fixture.
zcc=$root/build/zcc/bin
if [ ! -x "$zcc/as" ] || [ ! -x "$zcc/ld" ]; then
	(cd "$root" && make PLATFORM=x86_64 toolchain-zcc) > "$work/tools.log" 2>&1 ||
		fail "building the zcc host tools, see $work/tools.log"
fi
"$zcc/as" -o "$work/syms.o" "$script_dir/fixtures/syms.s" || fail "assembling the fixture"

# Builds the command.
cflags="-std=c11 -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -Wall -Wextra -Werror -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -I $root -include $root/tests/host-getprogname.h"
common=$root/userland/base/common
gcc $cflags -o "$work/nm" "$root/userland/base/nm/main.c" "$common/archive.c" \
	"$common/elf_symbols.c" "$common/command.c" || fail "building nm"
nm=$work/nm
cli=$work/cli
checks=0

step() {
	checks=$((checks + 1))
}

# expect_lines OUTPUT EXPECTED DESCRIPTION: the file OUTPUT is the text EXPECTED.
expect_lines() {
	printf '%s\n' "$2" > "$cli/expected.txt"
	cmp "$1" "$cli/expected.txt" > /dev/null || {
		cat "$1"
		fail "$3"
	}
}

cd "$cli" || fail "entering the work directory"
cp "$work/syms.o" syms.o

# The default form, sorted by name: d, f, g, l and the undefined u.
step
"$nm" syms.o > default.out || fail "nm ran"
expect_lines default.out "0000000000000000 D d
0000000000000000 T f
0000000000000006 T g
0000000000000008 d l
                 U u" "the default output"

# --defined-only writes the 4 defined symbols and not u; -U is the same.
step
"$nm" --defined-only syms.o > defined.out || fail "nm --defined-only ran"
expect_lines defined.out "0000000000000000 D d
0000000000000000 T f
0000000000000006 T g
0000000000000008 d l" "--defined-only output"
"$nm" -U syms.o > defined-short.out || fail "nm -U ran"
cmp defined.out defined-short.out > /dev/null || fail "-U is --defined-only"

# A file with 2 defined global symbols and 1 undefined one has 2 lines with -U -g.
step
"$nm" -U -g syms.o > defined-global.out || fail "nm -U -g ran"
expect_lines defined-global.out "0000000000000000 D d
0000000000000000 T f
0000000000000006 T g" "-U -g output"

# -S writes the size after the value; the undefined symbol has blanks.
step
"$nm" -S syms.o > size.out || fail "nm -S ran"
expect_lines size.out "0000000000000000 0000000000000008 D d
0000000000000000 0000000000000006 T f
0000000000000006 0000000000000001 T g
0000000000000008 0000000000000004 d l
                                  U u" "-S output"
"$nm" --print-size syms.o > size-long.out || fail "nm --print-size ran"
cmp size.out size-long.out > /dev/null || fail "--print-size is -S"

# -S follows the radix.
step
"$nm" -S -t d -U -g syms.o > size-d.out || fail "nm -S -t d ran"
expect_lines size-d.out "00000000000000000000 00000000000000000008 D d
00000000000000000000 00000000000000000006 T f
00000000000000000006 00000000000000000001 T g" "-S -t d output"

# --extern-only is -g: l is local and goes.
step
"$nm" --extern-only syms.o > extern.out || fail "nm --extern-only ran"
"$nm" -g syms.o > extern-short.out || fail "nm -g ran"
cmp extern.out extern-short.out > /dev/null || fail "--extern-only is -g"
expect_lines extern.out "0000000000000000 D d
0000000000000000 T f
0000000000000006 T g
                 U u" "-g output"

# --undefined-only is -u.
step
"$nm" --undefined-only syms.o > undefined.out || fail "nm --undefined-only ran"
expect_lines undefined.out "                 U u" "--undefined-only output"
"$nm" -u syms.o > undefined-short.out || fail "nm -u ran"
cmp undefined.out undefined-short.out > /dev/null || fail "-u is --undefined-only"

# -U and -u together are an error with the usage status.
step
"$nm" -U -u syms.o > /dev/null 2> both.err
status=$?
[ "$status" -eq 2 ] || fail "-U -u gives status 2 (is $status)"
"$nm" --defined-only --undefined-only syms.o > /dev/null 2> both-long.err
status=$?
[ "$status" -eq 2 ] || fail "--defined-only --undefined-only gives status 2 (is $status)"
grep usage both.err > /dev/null || fail "the usage line is written"

# --dynamic reads the dynamic table, as -D does.
step
"$zcc/ld" -shared -o libsyms.so syms.o || fail "linking the shared object"
"$nm" -D libsyms.so > dyn-short.out || fail "nm -D ran"
"$nm" --dynamic libsyms.so > dyn.out || fail "nm --dynamic ran"
cmp dyn.out dyn-short.out > /dev/null || fail "--dynamic is -D"
grep ' T f$' dyn.out > /dev/null || fail "the dynamic table has f"
"$nm" -D syms.o > /dev/null 2> /dev/null
status=$?
[ "$status" -eq 1 ] || fail "-D of an object without a dynamic table gives status 1 (is $status)"

# The mapping symbols of a riscv64 object ($x and $d) are not listed.
step
"$zcc/as" --target=riscv64 -o mapping.o "$script_dir/fixtures/mapping.s" || fail "assembling the riscv64 fixture"
grep -q '\$d' mapping.o || fail "the riscv64 object has mapping symbols"
"$nm" mapping.o > mapping.out || fail "nm of the riscv64 object ran"
expect_lines mapping.out "0000000000000000 T f" "the riscv64 output"

# The words after -- are operands, not options.
step
cp syms.o ./--defined-only
"$nm" -- --defined-only > dashes.out || fail "nm -- --defined-only ran"
cmp dashes.out default.out > /dev/null || fail "a file named --defined-only is read as a file"

# The options that were there before still work.
step
"$nm" -u -A syms.o > prefix.out || fail "nm -u -A ran"
expect_lines prefix.out "syms.o:                  U u" "-u -A output"
"$nm" -P syms.o > portable.out || fail "nm -P ran"
head -n 1 portable.out > portable.first
expect_lines portable.first "d D 0000000000000000 0000000000000008" "-P first line"
"$nm" -n -U syms.o > numeric.out || fail "nm -n -U ran"
expect_lines numeric.out "0000000000000000 D d
0000000000000000 T f
0000000000000006 T g
0000000000000008 d l" "-n -U output"

echo "nm-tests: PASS ($checks checks)"
exit 0
