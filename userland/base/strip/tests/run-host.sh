#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Builds the strip command with the host compiler and the sanitizers, runs
# the tests of its options, and prints one result line.
#
# usage: sh run-host.sh
#
# The fixture is assembled by the zcc assembler and the executable is linked
# by the zcc linker, both built under build/zcc/bin of the checkout (built
# with "make PLATFORM=x86_64 toolchain-zcc" when they are missing).  TMPDIR
# names the directory of the build products (default: build/tmp of the
# checkout).
#

set -u

script_dir=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$script_dir/../../../.." && pwd)
work=${TMPDIR:-$root/build/tmp}/strip-tests
rm -rf "$work"
mkdir -p "$work/cli"

fail() {
	echo "strip-tests: FAIL ($1)"
	exit 1
}

# Finds the tools of the fixture.
zcc=$root/build/zcc/bin
if [ ! -x "$zcc/as" ] || [ ! -x "$zcc/ld" ] || [ ! -x "$zcc/readelf" ] || [ ! -x "$zcc/ar" ]; then
	(cd "$root" && make PLATFORM=x86_64 toolchain-zcc) > "$work/tools.log" 2>&1 ||
		fail "building the zcc host tools, see $work/tools.log"
fi
"$zcc/as" -o "$work/debug.o" "$script_dir/fixtures/debug.s" || fail "assembling the fixture"
"$zcc/ld" -static -o "$work/debug.exe" "$work/debug.o" || fail "linking the executable"
"$zcc/as" -o "$work/group.o" "$script_dir/fixtures/group.s" || fail "assembling the group fixture"
"$zcc/as" -o "$work/label.o" "$script_dir/fixtures/label.s" || fail "assembling the label fixture"

# Builds the command.
cflags="-std=c11 -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -Wall -Wextra -Werror -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -I $root"
common=$root/userland/base/common
gcc $cflags -o "$work/strip" "$root/userland/base/strip/main.c" "$common/archive.c" \
	"$common/archive_index.c" "$common/elf_strip.c" "$common/elf_symbols.c" || fail "building strip"
strip=$work/strip
readelf=$zcc/readelf
cli=$work/cli
checks=0

step() {
	checks=$((checks + 1))
}

# has_section FILE NAME: the section table of the file lists the section.
has_section() {
	"$readelf" -S "$1" | grep " $2 " > /dev/null
}

cd "$cli" || fail "entering the work directory"
cp "$work/debug.o" debug.o
cp "$work/debug.exe" debug.exe
cp "$work/group.o" group.o
cp "$work/label.o" label.o

# The fixture has what the tests remove.
step
has_section debug.o .debug_info || fail "the object has .debug_info"
has_section debug.o .rela.debug_info || fail "the object has .rela.debug_info"
has_section debug.o .symtab || fail "the object has .symtab"
has_section debug.exe .symtab || fail "the executable has .symtab"

# -g removes .debug_info and its relocations and keeps .symtab.
step
cp debug.o g.o
"$strip" -g g.o || fail "strip -g ran"
if has_section g.o .debug_info; then fail "-g removes .debug_info"; fi
if has_section g.o .rela.debug_info; then fail "-g removes .rela.debug_info"; fi
has_section g.o .symtab || fail "-g keeps .symtab"
has_section g.o .text || fail "-g keeps .text"

# The stripped object still links.
step
"$zcc/ld" -static -o g.exe g.o || fail "linking the object stripped by -g"

# -S is -g, and a relocatable object is stripped the same by the default.
step
cp debug.o s.o
"$strip" -S s.o || fail "strip -S ran"
cmp s.o g.o > /dev/null || fail "-S is -g"
cp debug.o d.o
"$strip" d.o || fail "strip ran"
cmp d.o g.o > /dev/null || fail "an object is stripped the same with -s"

# The long options.
step
cp debug.o ld.o
"$strip" --strip-debug ld.o || fail "strip --strip-debug ran"
cmp ld.o g.o > /dev/null || fail "--strip-debug is -g"

# -g leaves the symbol table of an executable and -s removes it.
step
cp debug.exe ge.exe
"$strip" -g ge.exe || fail "strip -g of the executable ran"
has_section ge.exe .symtab || fail "-g keeps .symtab of the executable"
cp debug.exe se.exe
"$strip" -s se.exe || fail "strip -s of the executable ran"
if has_section se.exe .symtab; then fail "-s removes .symtab of the executable"; fi
cp debug.exe all.exe
"$strip" --strip-all all.exe || fail "strip --strip-all ran"
cmp all.exe se.exe > /dev/null || fail "--strip-all is -s"
cp debug.exe un.exe
"$strip" --strip-unneeded un.exe || fail "strip --strip-unneeded ran"
cmp un.exe se.exe > /dev/null || fail "--strip-unneeded is -s"
cp debug.exe default.exe
"$strip" default.exe || fail "strip of the executable ran"
cmp default.exe se.exe > /dev/null || fail "the default is -s"

# The last of -g and -s decides.
step
cp debug.exe gs.exe
"$strip" -g -s gs.exe || fail "strip -g -s ran"
cmp gs.exe se.exe > /dev/null || fail "-g -s is -s"
cp debug.exe sg.exe
"$strip" -s -g sg.exe || fail "strip -s -g ran"
cmp sg.exe ge.exe > /dev/null || fail "-s -g is -g"

# -o writes the result to the output file and leaves the input as it is.
step
cp debug.o in.o
"$strip" -g -o out.o in.o || fail "strip -g -o ran"
cmp in.o debug.o > /dev/null || fail "-o leaves the input as it is"
cmp out.o g.o > /dev/null || fail "-o writes the stripped file"
"$strip" -o out.exe debug.exe || fail "strip -o of the executable ran"
cmp out.exe se.exe > /dev/null || fail "-o of the executable is stripped"
cmp debug.exe "$work/debug.exe" > /dev/null || fail "-o leaves the executable as it is"

# The output file is a copy when there is nothing to remove, and has the mode of the input.
step
chmod 750 g.o
"$strip" -g -o copy.o g.o || fail "strip -g -o of a stripped object ran"
cmp copy.o g.o > /dev/null || fail "the output is a copy when nothing is removed"
mode=$(stat -c %a copy.o)
[ "$mode" = "750" ] || fail "the output has the mode of the input (is $mode)"

# -o with two operands is a usage error.
step
cp debug.o t1.o
cp debug.o t2.o
"$strip" -o out2.o t1.o t2.o 2> /dev/null
status=$?
[ "$status" -eq 2 ] || fail "-o with two operands gives status 2 (is $status)"
[ ! -e out2.o ] || fail "no output file is made for the usage error"
cmp t1.o debug.o > /dev/null || fail "the operands are untouched"

# Two operands are both stripped.
step
"$strip" -g t1.o t2.o || fail "strip of two operands ran"
cmp t1.o g.o > /dev/null || fail "the first operand is stripped"
cmp t2.o g.o > /dev/null || fail "the second operand is stripped"

# A bad operand fails and the other operand is still stripped.
step
cp debug.o ok.o
printf 'text\n' > text.txt
if "$strip" -g text.txt ok.o 2> /dev/null; then fail "a text file is refused"; fi
cmp ok.o g.o > /dev/null || fail "the operand after a failure is stripped"

# An archive: -g strips each member and keeps the index, -o leaves the input.
step
"$zcc/ar" rcs lib.a debug.o || fail "making the archive"
cp lib.a lib-in.a
"$strip" -g -o lib-out.a lib.a || fail "strip -g -o of an archive ran"
cmp lib.a lib-in.a > /dev/null || fail "-o leaves the archive as it is"
mkdir ex
(cd ex && "$zcc/ar" x ../lib-out.a) || fail "extracting the stripped archive"
if has_section ex/debug.o .debug_info; then fail "the member of the archive has no .debug_info"; fi
has_section ex/debug.o .symtab || fail "the member of the archive keeps .symtab"
"$strip" -g lib.a || fail "strip -g of an archive ran"
cmp lib.a lib-out.a > /dev/null || fail "in place and -o give the same archive"

# -g removes a section group that holds debugging sections only, with its
# members, and keeps a group of code.
step
has_section group.o .debug_info || fail "the group object has .debug_info"
[ "$("$readelf" -S group.o | grep -c ' .group ')" = 2 ] || fail "the group object has 2 groups"
cp group.o gg.o
"$strip" -g gg.o || fail "strip -g of the group object ran"
if has_section gg.o .debug_info; then fail "-g removes the .debug_info of a group"; fi
if has_section gg.o .rela.debug_info; then fail "-g removes the .rela.debug_info of a group"; fi
[ "$("$readelf" -S gg.o | grep -c ' .group ')" = 1 ] || fail "-g removes the debugging group and keeps the group of code"
has_section gg.o .text.f || fail "-g keeps the member of the group of code"
"$zcc/ld" -static -o gg-linked gg.o || fail "the stripped group object is linkable"
"$strip" -g gg.o || fail "strip -g of a stripped group object ran"

# strip with no option treats a relocatable object as -g does.
step
cp group.o gn.o
"$strip" gn.o || fail "strip of the group object ran"
if has_section gn.o .debug_info; then fail "strip removes the .debug_info of a group"; fi
[ "$("$readelf" -S gn.o | grep -c ' .group ')" = 1 ] || fail "strip removes the debugging group and keeps the group of code"

# A label of a debugging section that a kept relocation names keeps the group:
# the label is not turned into an absolute symbol.
step
cp label.o gl.o
"$strip" -g gl.o || fail "strip -g of the label object ran"
has_section gl.o .debug_str || fail "-g keeps the section a kept relocation names"
[ "$("$readelf" -S gl.o | grep -c ' .group ')" = 1 ] || fail "-g keeps the group of the label"
if "$readelf" -s gl.o | grep ' ABS lbl$' > /dev/null; then fail "the label is not made absolute"; fi
"$readelf" -s gl.o | grep ' lbl$' > /dev/null || fail "the label stays"

# The usage errors.
step
"$strip" 2> /dev/null
status=$?
[ "$status" -eq 2 ] || fail "no operand gives status 2 (is $status)"
"$strip" -x debug.o 2> /dev/null
status=$?
[ "$status" -eq 2 ] || fail "an unknown option gives status 2 (is $status)"

echo "strip-tests: PASS ($checks checks)"
exit 0
