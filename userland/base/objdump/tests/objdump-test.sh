#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Checks the output of the objdump command on the assembled and linked
# fixtures.
#
# usage: sh objdump-test.sh OBJDUMP FIXTURE-DIRECTORY WORK-DIRECTORY
#
# Every expected value below is written by hand from the fixture sources
# (tests/fixtures/*.s) and from the output forms of the command: the sizes
# follow from the instructions and data, the bytes of a call are e8 and a
# 32-bit field the relocation fills (a RELA relocation leaves it zero), the
# relocation of a call to an undefined function is PLT32 with the addend -4.
# None of them is copied from the output of the code under test.  The last
# line printed is "checks N" when every check passed.
#

set -u

objdump=$1
fixtures=$2
work=$3/checks
rm -rf "$work"
mkdir -p "$work"

checks=0
failures=0

# Counts one passed check.
pass() {
	checks=$((checks + 1))
}

# Counts one failed check and says what failed.
fail() {
	checks=$((checks + 1))
	failures=$((failures + 1))
	echo "FAIL: $1"
}

# expect_equal NAME ACTUAL EXPECTED
expect_equal() {
	if [ "$2" = "$3" ]; then
		pass
	else
		fail "$1: got '$2', want '$3'"
	fi
}

# expect_match NAME FILE PATTERN: a line of the file matches the pattern.
expect_match() {
	if grep -Eq -e "$3" "$2"; then
		pass
	else
		fail "$1: no line of $2 matches '$3'"
	fi
}

# expect_nomatch NAME FILE PATTERN: no line of the file matches the pattern.
expect_nomatch() {
	if grep -Eq -e "$3" "$2"; then
		fail "$1: a line of $2 matches '$3'"
	else
		pass
	fi
}

# expect_same NAME ACTUAL EXPECTED: two files are the same.
expect_same() {
	if cmp -s "$2" "$3"; then
		pass
	else
		fail "$1: $2 differs from $3"
		diff "$3" "$2" | head -20
	fi
}

# run OUTPUT ARGUMENTS...: runs objdump, keeps stdout in OUTPUT and stderr in
# OUTPUT.err, and sets status.
run() {
	out=$1
	shift
	"$objdump" "$@" > "$out" 2> "$out.err"
	status=$?
}

# body OUTPUT: the output without its first line, the one that names the file.
body() {
	tail -n +2 "$1"
}

# code_row ADDRESS BYTES TEXT: one row of the code, the bytes padded to seven.
code_row() {
	printf '    %s:\t%-21s\t%s\n' "$1" "$2 " "$3"
}

# contents_row ADDRESS-IN-HEX BYTES CHARACTERS: one row of the contents of an
# ELF64 file, the bytes padded to the width of four groups of four.
contents_row() {
	printf '%016x  %-35s  %s\n' "$1" "$2" "$3"
}

object=$fixtures/object.o
small=$fixtures/small.o
program=$fixtures/program
library=$fixtures/libc.so

# ---------------------------------------------------------------------------
# The line that names the file, and -f.

run "$work/object-f" -f "$object"
expect_equal "object -f status" "$status" 0
expect_equal "object -f first line" "$(head -n 1 "$work/object-f")" "File: $object (ELF64, little-endian, Advanced Micro Devices X86-64)"
expect_equal "object -f type" "$(sed -n 2p "$work/object-f")" "  type: REL"
expect_equal "object -f flags" "$(sed -n 3p "$work/object-f")" "  flags: 0x0"
expect_equal "object -f start address" "$(sed -n 4p "$work/object-f")" "  start address: 0x0000000000000000"
expect_equal "object -f line count" "$(wc -l < "$work/object-f" | tr -d ' ')" 4

run "$work/program-f" -f "$program"
expect_equal "program -f type" "$(sed -n 2p "$work/program-f")" "  type: DYN"
entry=$(sed -n 's/^  start address: 0x//p' "$work/program-f")
run "$work/program-t" -t "$program"
start=$(awk '$NF == "_start" { print $1; exit }' "$work/program-t")
expect_equal "program entry is _start" "$entry" "$start"

# ---------------------------------------------------------------------------
# -h: the sections of the object.  The sizes follow from the fixture: .text
# is a call and a return (6), .data is "ABC" and a zero (4), .rodata is 17
# characters (0x11), .bss is 16 (0x10).

run "$work/object-h" -h "$object"
expect_equal "object -h status" "$status" 0
expect_match "object -h heading" "$work/object-h" '^Sections:$'
expect_match "object -h columns" "$work/object-h" '^Idx +Name +Size +VMA +LMA +Offset +Align +Flags$'

section_row() {
	awk -v n="$2" '$2 == n { print; exit }' "$1"
}

check_section() {
	name=$1
	size=$2
	flags=$3
	row=$(section_row "$work/object-h" "$name")
	expect_equal "object -h $name size" "$(echo "$row" | awk '{ print $3 }')" "$size"
	expect_equal "object -h $name flags" "$(echo "$row" | awk '{ print $NF }')" "$flags"
}

check_section .text 00000006 ALLOC,LOAD,CODE,READONLY,RELOC
check_section .data 00000004 ALLOC,LOAD,DATA
check_section .bss 00000010 ALLOC,DATA
check_section .rodata 00000011 ALLOC,LOAD,DATA,READONLY
check_section .rela.text 00000018 READONLY
expect_nomatch "object -h leaves out the empty section" "$work/object-h" '^0 '

# The sections of the linked program: the section a relocation section
# applies to is marked, the one the dynamic linker fills is too.
run "$work/program-h" -h "$program"
expect_equal "program -h .text flags" "$(section_row "$work/program-h" .text | awk '{ print $NF }')" ALLOC,LOAD,CODE,READONLY
expect_equal "program -h .plt flags" "$(section_row "$work/program-h" .plt | awk '{ print $NF }')" ALLOC,LOAD,CODE,READONLY
expect_equal "program -h .dynamic flags" "$(section_row "$work/program-h" .dynamic | awk '{ print $NF }')" ALLOC,LOAD,DATA
expect_equal "program -h .interp size" "$(section_row "$work/program-h" .interp | awk '{ print $3 }')" 0000000b

# ---------------------------------------------------------------------------
# -t and -T.

run "$work/object-t" -t "$object"
expect_equal "object -t status" "$status" 0
expect_match "object -t heading" "$work/object-t" '^Symbols:$'
expect_match "object -t f" "$work/object-t" '^0{16} g F \.text +00000006 f$'
expect_match "object -t d" "$work/object-t" '^0{16} g O \.data +00000004 d$'
expect_match "object -t g" "$work/object-t" '^0{16} g - \*UND\* +00000000 g$'
expect_match "object -t section symbol" "$work/object-t" '^0{16} l S \.rodata +00000000 \.rodata$'
expect_nomatch "object -t has no dynamic table" "$work/object-t" 'Dynamic symbols'

run "$work/object-T" -T "$object"
expect_equal "object -T of a file without a dynamic table" "$(body "$work/object-T" | wc -c | tr -d ' ')" 0

run "$work/program-T" -T "$program"
expect_match "program -T heading" "$work/program-T" '^Dynamic symbols:$'
expect_match "program -T g" "$work/program-T" '^0{16} g F \*UND\* +00000000 g$'
expect_match "program -T h" "$work/program-T" '^0{16} g F \*UND\* +00000000 h$'
expect_nomatch "program -T has no static table" "$work/program-T" '^Symbols:$'

run "$work/library-T" -T "$library"
expect_match "library -T g" "$work/library-T" '^[0-9a-f]{16} g F \.text +00000001 g$'
expect_match "library -T h" "$work/library-T" '^[0-9a-f]{16} g F \.text +00000001 h$'

# ---------------------------------------------------------------------------
# -r and -R.

run "$work/object-r" -r "$object"
expect_equal "object -r status" "$status" 0
expect_match "object -r heading" "$work/object-r" '^Relocations for \[\.text\]:$'
expect_match "object -r call" "$work/object-r" '^0{15}1 R_X86_64_PLT32 +g-0x4$'
expect_equal "object -r lines" "$(body "$work/object-r" | grep -c .)" 2

run "$work/object-R" -R "$object"
expect_equal "object -R of an object has no loaded table" "$(body "$work/object-R" | wc -c | tr -d ' ')" 0

run "$work/program-r" -r "$program"
expect_equal "program -r has no table that is not loaded" "$(body "$work/program-r" | wc -c | tr -d ' ')" 0

# The data word hp holds the address of h, and the first call goes through the
# table of the dynamic linker, which fills the entry for g.
run "$work/program-R" -R "$program"
hp=$(awk '$NF == "hp" { print $1; exit }' "$work/program-t")
expect_match "program -R heading" "$work/program-R" '^Relocations for \['
expect_match "program -R hp" "$work/program-R" "^$hp R_X86_64_64 +h\$"
expect_match "program -R g" "$work/program-R" '^[0-9a-f]{16} R_X86_64_JUMP_SLOT +g$'

# ---------------------------------------------------------------------------
# -s: the contents.  The .rodata section is 17 characters, one more than a row.

run "$work/object-s" -s "$object"
expect_equal "object -s status" "$status" 0
{
	printf '\nContents of section .text:\n'
	contents_row 0 'e8000000 00c3' '......'
	printf '\nContents of section .data:\n'
	contents_row 0 '41424300' 'ABC.'
	printf '\nContents of section .rodata:\n'
	contents_row 0 '30313233 34353637 38396162 63646566' '0123456789abcdef'
	contents_row 16 '67' 'g'
} > "$work/object-s.expected"
body "$work/object-s" > "$work/object-s.body"
expect_same "object -s" "$work/object-s.body" "$work/object-s.expected"
expect_nomatch "object -s leaves out .bss" "$work/object-s" 'section \.bss'
expect_nomatch "object -s leaves out the tables" "$work/object-s" 'section \.(symtab|strtab|shstrtab|rela\.text)'

# The range is in addresses: the object's sections start at 0, so [1, 3) is
# the two bytes "BC" of .data and the 2 bytes at 1 and 2 of .text.
run "$work/object-s-range" -s --start-address=1 --stop-address=3 "$object"
{
	printf '\nContents of section .text:\n'
	contents_row 1 '0000' '..'
	printf '\nContents of section .data:\n'
	contents_row 1 '4243' 'BC'
	printf '\nContents of section .rodata:\n'
	contents_row 1 '3132' '12'
} > "$work/object-s-range.expected"
body "$work/object-s-range" > "$work/object-s-range.body"
expect_same "object -s range" "$work/object-s-range.body" "$work/object-s-range.expected"

# The pointer of the program is empty before the dynamic linker fills it.
run "$work/program-s" -s "$program"
expect_match "program -s .interp" "$work/program-s" '^Contents of section \.interp:$'
expect_match "program -s .interp text" "$work/program-s" '2f6c6962 2f6c642e 736f00 +/lib/ld\.so\.$'

# ---------------------------------------------------------------------------
# -d: the code of the fixtures is x86_64, so the decoder of x86_64 writes it.

run "$work/small-d" -d "$small"
expect_equal "small -d status" "$status" 0
{
	printf '\nDisassembly of section .text:\n'
	printf '\n0000000000000000 <main>:\n'
	code_row 0 90 'nop'
	code_row 1 90 'nop'
	code_row 2 c3 'ret'
} > "$work/small-d.expected"
body "$work/small-d" > "$work/small-d.body"
expect_same "small -d" "$work/small-d.body" "$work/small-d.expected"

# One byte of the range: the symbol before the range does not head it.
run "$work/small-d-range" -d --start-address=1 --stop-address=2 "$small"
{
	printf '\nDisassembly of section .text:\n'
	code_row 1 90 'nop'
} > "$work/small-d-range.expected"
body "$work/small-d-range" > "$work/small-d-range.body"
expect_same "small -d range" "$work/small-d-range.body" "$work/small-d-range.expected"
expect_equal "small -d range rows" "$(grep -c '^    [0-9a-f]*:' "$work/small-d-range")" 1

# A range that holds nothing of the section writes no section.
run "$work/small-d-empty" -d --start-address=3 "$small"
expect_equal "small -d past the end" "$(body "$work/small-d-empty" | wc -c | tr -d ' ')" 0

run "$work/small-d-before" -d --stop-address=0 "$small"
expect_equal "small -d stop at the start" "$(body "$work/small-d-before" | wc -c | tr -d ' ')" 0

# -d with -r: the relocation falls inside the second byte (offset 1) of the
# call, so it follows that row.  The call is e8 and a 32-bit field that is zero
# in the object, so its target is the address of the next instruction, 5.
run "$work/object-dr" -d -r "$object"
{
	printf '\nDisassembly of section .text:\n'
	printf '\n0000000000000000 <f>:\n'
	code_row 0 'e8 00 00 00 00' 'call 0x5 <f+0x5>'
	printf '\t\t\t1: R_X86_64_PLT32\tg-0x4\n'
	code_row 5 c3 'ret'
} > "$work/object-dr.expected"
# The table of -r comes before the code.
sed -n '/^Disassembly of section/,$p' "$work/object-dr" > "$work/object-dr.body"
sed 1d "$work/object-dr.expected" > "$work/object-dr.expected2"
expect_same "object -d -r" "$work/object-dr.body" "$work/object-dr.expected2"
expect_match "object -d -r keeps the table of -r" "$work/object-dr" '^Relocations for \[\.text\]:$'

# Without -r the code has no relocation lines.
run "$work/object-d" -d "$object"
expect_nomatch "object -d has no relocation line" "$work/object-d" 'R_X86_64'
expect_equal "object -d sections" "$(grep -c '^Disassembly of section' "$work/object-d")" 1

# -D takes every section that has contents: .text, .data and .rodata.
run "$work/object-D" -D "$object"
expect_equal "object -D sections" "$(grep '^Disassembly of section' "$work/object-D" | tr '\n' ' ')" "Disassembly of section .text: Disassembly of section .data: Disassembly of section .rodata: "
expect_match "object -D .data head" "$work/object-D" '^0{16} <d>:$'
expect_match "object -D .data first byte" "$work/object-D" "^    0:	41 {19}	\\.byte 0x41\$"
expect_match "object -D .data last byte" "$work/object-D" "^    3:	00 {19}	\\.byte 0x00\$"
expect_match "object -D .rodata last byte" "$work/object-D" "^    10:	67 {19}	\\.byte 0x67\$"

# The linked program: the heads and the addresses are those of the program.
run "$work/program-d" -d "$program"
expect_match "program -d plt" "$work/program-d" '^Disassembly of section \.plt:$'
expect_match "program -d text" "$work/program-d" '^Disassembly of section \.text:$'
expect_match "program -d head" "$work/program-d" "^$start <_start>:\$"
expect_match "program -d first row" "$work/program-d" "^    $(echo "$start" | sed 's/^0*//'):	e8 eb ff ff ff {7}	call 0x1000\$"

# An address that an instruction names is followed by the symbol at or before
# it in its section: the call names the start of b, the jump a label of its
# own (c, one byte after the two of the jump), and the load names d plus 4 in
# .data.  The entry of the procedure linkage table above has no symbol, so it
# has no name.
run "$work/branch-d" -d "$fixtures/branch"
expect_equal "branch -d status" "$status" 0
expect_match "branch -d call" "$work/branch-d" '	call 0x[0-9a-f]+ <b>$'
expect_match "branch -d jump" "$work/branch-d" '	jmp 0x[0-9a-f]+ <c>$'
expect_match "branch -d RIP-relative" "$work/branch-d" '	leaq 0x[0-9a-f]+\(%rip\), %rax  # 0x[0-9a-f]+ <d\+0x4>$'
expect_nomatch "program -d plt entry has no name" "$work/program-d" '# 0x[0-9a-f]+ <'

# Of the symbols at one address, a function names it before a label that comes
# after it in the table.
expect_match "branch -d function before label" "$work/branch-d" '	call 0x[0-9a-f]+ <e>$'

# The mapping symbols of arm64 ($x before code, $d before data), which the GNU
# assembler makes, head no part and name no address: the call names the
# function, which shares its address with a $x after it in the table.  Checked
# only when the host has that assembler.
gnu_as=${AARCH64_AS:-aarch64-linux-gnu-as}
if command -v "$gnu_as" > /dev/null 2>&1; then
	printf '%s\n' '	.text' '	.globl	f' '	.type	f, %function' 'f:' '	bl	g' '	nop' \
	    '	.word	0x12345678' '	.type	g, %function' 'g:' '	ret' > "$work/mapping.s"
	if "$gnu_as" -o "$work/mapping.o" "$work/mapping.s" 2> "$work/mapping.as.err"; then
		run "$work/mapping-d" -d "$work/mapping.o"
		expect_equal "mapping -d status" "$status" 0
		expect_nomatch "mapping -d no mapping symbol" "$work/mapping-d" '<[$]'
		expect_match "mapping -d bl names g" "$work/mapping-d" '	bl 0x[0-9a-f]+ <g>$'
		expect_match "mapping -d head f" "$work/mapping-d" '^0{16} <f>:$'
		expect_match "mapping -d head g" "$work/mapping-d" '^0{15}c <g>:$'
	else
		fail "mapping: $gnu_as could not assemble $work/mapping.s"
	fi
fi

# ---------------------------------------------------------------------------
# More than one file, and a file that cannot be written.

run "$work/two" -f "$object" "$small"
expect_equal "two files status" "$status" 0
expect_equal "two files names" "$(grep -c '^File: ' "$work/two")" 2
expect_equal "two files separator" "$(sed -n 5p "$work/two")" ""
expect_equal "two files second" "$(sed -n 6p "$work/two" | sed 's/ .*//')" "File:"

echo 'not an elf file' > "$work/text"
run "$work/mixed" -f "$work/text" "$small"
expect_equal "mixed status" "$status" 1
expect_equal "mixed error" "$(cat "$work/mixed.err")" "objdump: $work/text: not a valid ELF file"
expect_match "mixed second file" "$work/mixed" '^File: .*small\.o '

run "$work/missing" -f "$work/no-such-file"
expect_equal "missing status" "$status" 1
expect_match "missing error" "$work/missing.err" 'no-such-file: No such file'

# ---------------------------------------------------------------------------
# The command line.

run "$work/usage-none" "$small"
expect_equal "no option status" "$status" 2
run "$work/usage-nofile" -f
expect_equal "no file status" "$status" 2
run "$work/usage-bad" -M "$small"
expect_equal "unknown option status" "$status" 2
run "$work/usage-intel" -d -M intel "$small"
expect_equal "-M intel status" "$status" 2
run "$work/usage-address" -d --start-address=zz "$small"
expect_equal "bad address status" "$status" 2
run "$work/usage-negative" -d --stop-address=-1 "$small"
expect_equal "negative address status" "$status" 2
run "$work/usage-hex" -d --start-address=0x1 --stop-address=2 "$small"
expect_equal "hex address status" "$status" 0
expect_equal "hex address rows" "$(grep -c '^    [0-9a-f]*:' "$work/usage-hex")" 1

# Bundled options are the same as separate ones.
run "$work/bundle-a" -fhtrs "$object"
run "$work/bundle-b" -f -h -t -r -s "$object"
expect_same "bundled options" "$work/bundle-a" "$work/bundle-b"

# ---------------------------------------------------------------------------
# Damaged files: truncations and overwritten bytes never crash the command
# (the build has the sanitizers on), and the exit status is 0 or 1.

damage_ok() {
	name=$1
	file=$2
	if [ "$status" -gt 1 ]; then
		fail "$name: status $status"
	elif grep -q -E 'Sanitizer|runtime error' "$file.err"; then
		fail "$name: sanitizer report"
	else
		pass
	fi
}

for source in "$program" "$object"; do
	base=$(basename "$source")
	size=$(wc -c < "$source" | tr -d ' ')

	# The first 200 truncations one byte apart, then every 97th size.
	cut=0
	while [ "$cut" -lt "$size" ]; do
		head -c "$cut" "$source" > "$work/cut-$base"
		run "$work/cut-$base.out" -fhtTrRsD -r "$work/cut-$base"
		damage_ok "$base truncated to $cut" "$work/cut-$base.out"
		if [ "$cut" -lt 200 ]; then
			cut=$((cut + 1))
		else
			cut=$((cut + 97))
		fi
	done

	# Every byte of the header overwritten with 0xff.
	offset=0
	while [ "$offset" -lt 128 ]; do
		cp "$source" "$work/hit-$base"
		printf '\377' | dd of="$work/hit-$base" bs=1 seek="$offset" conv=notrunc 2> /dev/null
		run "$work/hit-$base.out" -fhtTrRsD -r "$work/hit-$base"
		damage_ok "$base byte $offset set to 0xff" "$work/hit-$base.out"
		offset=$((offset + 1))
	done
done

if [ "$failures" -ne 0 ]; then
	echo "objdump-test: $failures of $checks checks failed"
	exit 1
fi

echo "checks $checks"
exit 0
