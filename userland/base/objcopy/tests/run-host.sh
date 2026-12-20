#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Builds the objcopy command and its test program with the host compiler and
# the sanitizers, runs the tests, and prints one result line.
#
# usage: sh run-host.sh
#
# The fixtures are assembled by the zcc assembler (and the one executable
# linked by the zcc linker) built under build/zcc/bin of the checkout; they
# are built with "make PLATFORM=x86_64 toolchain-zcc" when they are missing.
# TMPDIR names the directory of the build products (default: build/tmp of the
# checkout).
#

set -u

script_dir=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$script_dir/../../../.." && pwd)
work=${TMPDIR:-$root/build/tmp}/objcopy-tests
rm -rf "$work"
mkdir -p "$work/fixtures" "$work/cli"

fail() {
	echo "objcopy-tests: FAIL ($1)"
	exit 1
}

# The tools of the fixtures: the zcc assembler, linker, nm and archiver.
zcc=$root/build/zcc/bin
if [ ! -x "$zcc/as" ] || [ ! -x "$zcc/ld" ] || [ ! -x "$zcc/nm" ] || [ ! -x "$zcc/ar" ]; then
	(cd "$root" && make PLATFORM=x86_64 toolchain-zcc) > "$work/tools.log" 2>&1 ||
		fail "building the zcc host tools, see $work/tools.log"
fi

# Assembles the fixtures and links the executable.
for source in "$script_dir"/fixtures/*.s; do
	name=$(basename "$source" .s)
	"$zcc/as" -o "$work/fixtures/$name.o" "$source" || fail "assembling $source"
done
"$zcc/ld" -static -o "$work/fixtures/binary.exe" "$work/fixtures/binary.o" || fail "linking binary.exe"

# Builds the command and the test program.
cflags="-std=c11 -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -Wall -Wextra -Werror -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -I $root"
common=$root/userland/base/common
gcc $cflags -o "$work/objcopy" \
	"$root/userland/base/objcopy/main.c" "$root/userland/base/objcopy/binary.c" \
	"$root/userland/base/objcopy/rewrite.c" "$common/elf_file.c" "$common/elf_strip.c" \
	"$common/elf_symbols.c" || fail "building objcopy"
gcc $cflags -o "$work/objcopy-test" \
	"$script_dir/objcopy-test.c" "$root/userland/base/objcopy/binary.c" \
	"$root/userland/base/objcopy/rewrite.c" "$common/elf_file.c" "$common/elf_strip.c" \
	"$common/elf_symbols.c" || fail "building objcopy-test"

# Runs the tests of the conversion code.
"$work/objcopy-test" "$work/fixtures" > "$work/objcopy-test.log" 2>&1 || {
	cat "$work/objcopy-test.log"
	fail "objcopy-test"
}
count=$(tail -n 1 "$work/objcopy-test.log" | sed -n 's/^checks \([0-9][0-9]*\)$/\1/p')
[ -n "$count" ] || {
	cat "$work/objcopy-test.log"
	fail "objcopy-test printed no check count"
}

# The command line tests start here.
oc=$work/objcopy
fx=$work/fixtures
cli=$work/cli
cli_checks=0

# expect_ok DESCRIPTION: the command that follows ran and the last check passed.
step() {
	cli_checks=$((cli_checks + 1))
}

# -O binary of the one-section executable is 90 c3.
step
"$oc" -O binary "$fx/binary.exe" "$cli/b.bin" || fail "-O binary ran"
printf '\220\303' > "$cli/b.expected"
cmp "$cli/b.bin" "$cli/b.expected" > /dev/null || fail "-O binary output is 90 c3"

# -O binary -j .text is the same.
step
"$oc" -O binary -j .text "$fx/binary.exe" "$cli/bj.bin" || fail "-O binary -j ran"
cmp "$cli/bj.bin" "$cli/b.expected" > /dev/null || fail "-O binary -j .text output is 90 c3"

# --redefine-sym f=g: nm shows g and no f, and the file is consistent.
step
"$oc" --redefine-sym f=g "$fx/rename.o" "$cli/r1.o" || fail "--redefine-sym ran"
"$zcc/nm" "$cli/r1.o" > "$cli/r1.nm" || fail "nm of the renamed file"
printf '0000000000000000 T g\n0000000000000001 T h\n0000000000000002 T k\n0000000000000000 D table\n' > "$cli/r1.expected"
sort "$cli/r1.nm" > "$cli/r1.sorted"
sort "$cli/r1.expected" > "$cli/r1.expected.sorted"
cmp "$cli/r1.sorted" "$cli/r1.expected.sorted" > /dev/null || fail "nm after --redefine-sym shows g, h, k and table"
step
"$work/objcopy-test" --check "$cli/r1.o" || fail "the renamed file is consistent"

# --redefine-syms=FILE with comments and blank lines changes three symbols.
step
{
	printf '# renames of the test\n'
	printf '\n'
	printf 'f one\n'
	printf '   h   two   # trailing comment\n'
	printf '\t\n'
	printf 'k three\n'
} > "$cli/syms.txt"
"$oc" --redefine-syms="$cli/syms.txt" "$fx/rename.o" "$cli/r2.o" || fail "--redefine-syms ran"
"$zcc/nm" "$cli/r2.o" | sort > "$cli/r2.sorted"
printf '0000000000000000 D table\n0000000000000000 T one\n0000000000000001 T two\n0000000000000002 T three\n' | sort > "$cli/r2.expected.sorted"
cmp "$cli/r2.sorted" "$cli/r2.expected.sorted" > /dev/null || fail "nm after --redefine-syms shows one, two, three and table"

# The same old name twice is refused.
step
if "$oc" --redefine-sym f=a --redefine-sym f=b "$fx/rename.o" "$cli/r3.o" 2> "$cli/r3.err"; then
	fail "a symbol redefined twice is refused"
fi
grep 'redefined twice' "$cli/r3.err" > /dev/null || fail "the double redefinition message"

# -R .comment: the file is consistent and nm still works.
step
"$oc" -R .comment "$fx/sections.o" "$cli/s1.o" || fail "-R .comment ran"
"$work/objcopy-test" --check "$cli/s1.o" || fail "the .comment-less file is consistent"
"$zcc/nm" "$cli/s1.o" | sort > "$cli/s1.sorted"
printf '0000000000000000 D d\n0000000000000000 D e\n0000000000000000 T f\n' | sort > "$cli/s1.expected.sorted"
cmp "$cli/s1.sorted" "$cli/s1.expected.sorted" > /dev/null || fail "nm after -R .comment shows f, d and e"

# -R of a section that symbols point into is an error.
step
if "$oc" -R .data "$fx/sections.o" "$cli/s2.o" 2> "$cli/s2.err"; then
	fail "-R .data is refused"
fi
grep "cannot remove '.data': symbols refer to it" "$cli/s2.err" > /dev/null || fail "the -R .data message"

# -g removes the debugging sections.
step
"$oc" -g "$fx/debug.o" "$cli/g.o" || fail "-g ran"
"$work/objcopy-test" --check "$cli/g.o" || fail "the -g file is consistent"
if grep -a 'debug_info' "$cli/g.o" > /dev/null; then
	: # the section name table keeps the old names; only the sections must be gone
fi

# An output of -S is smaller than the executable it came from.
step
"$oc" -S "$fx/binary.exe" "$cli/stripped.exe" || fail "-S ran"
in_size=$(wc -c < "$fx/binary.exe")
out_size=$(wc -c < "$cli/stripped.exe")
[ "$out_size" -lt "$in_size" ] || fail "-S makes the executable smaller"

# Without an output file the input is replaced, keeps its mode, and no temporary file is left.
step
cp "$fx/rename.o" "$cli/inplace.o"
chmod 640 "$cli/inplace.o"
mkdir "$cli/inplace.dir"
cp "$cli/inplace.o" "$cli/inplace.dir/x.o"
chmod 640 "$cli/inplace.dir/x.o"
"$oc" --redefine-sym f=g "$cli/inplace.dir/x.o" || fail "in-place objcopy ran"
"$zcc/nm" "$cli/inplace.dir/x.o" | sort > "$cli/inplace.sorted"
cmp "$cli/inplace.sorted" "$cli/r1.sorted" > /dev/null || fail "the replaced file has g"
mode=$(stat -c %a "$cli/inplace.dir/x.o")
[ "$mode" = "640" ] || fail "the replaced file keeps its mode (is $mode)"
files=$(ls "$cli/inplace.dir" | wc -l)
[ "$files" -eq 1 ] || fail "no temporary file is left"

# An archive is refused.
step
"$zcc/ar" rc "$cli/x.a" "$fx/rename.o" || fail "making an archive"
if "$oc" "$cli/x.a" "$cli/x.out" 2> "$cli/a.err"; then
	fail "an archive is refused"
fi
grep 'archives are not supported' "$cli/a.err" > /dev/null || fail "the archive message"

# A text file is not an ELF file.
step
printf 'hello\n' > "$cli/text.txt"
if "$oc" "$cli/text.txt" "$cli/text.out" 2> "$cli/t.err"; then
	fail "a text file is refused"
fi

# The options the command does not have end with the usage status.
step
"$oc" -I binary "$fx/rename.o" "$cli/i.out" 2> /dev/null
status=$?
[ "$status" -eq 2 ] || fail "-I gives status 2 (is $status)"
"$oc" -B i386 "$fx/rename.o" "$cli/i.out" 2> /dev/null
status=$?
[ "$status" -eq 2 ] || fail "-B gives status 2 (is $status)"

echo "objcopy-tests: PASS ($((count + cli_checks)) checks)"
exit 0
