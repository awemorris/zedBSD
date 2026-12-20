#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Checks the output of the readelf command on the assembled and linked
# fixtures.
#
# usage: sh readelf-test.sh READELF FIXTURE-DIRECTORY WORK-DIRECTORY
#
# Every expected value below is written by hand from the fixture sources
# (tests/fixtures/*.s) and from the ELF specifications: the sizes follow from
# the instructions, the section a symbol is in follows from the order the
# table lists, the link and info fields of a relocation section follow from
# the rule that they name the symbol table and the section it applies to.
# None of them is copied from the output of the code under test.  The last
# line printed is "checks N" when every check passed.
#

set -u

readelf=$1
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

# field FILE KEYCOLUMN KEY VALUECOLUMN: the value column of the first line
# whose key column is the key.
field() {
	awk -v kc="$2" -v k="$3" -v vc="$4" '$kc == k { print $vc; exit }' "$1"
}

# run OUTPUT ARGUMENTS...: runs readelf, keeps stdout in OUTPUT and stderr in
# OUTPUT.err, and sets status.
run() {
	out=$1
	shift
	"$readelf" "$@" > "$out" 2> "$out.err"
	status=$?
}

# bytes N...: writes the bytes of the decimal numbers given.
bytes() {
	for value in "$@"; do
		printf "\\$(printf '%03o' "$value")"
	done
}

# zeros N: writes N zero bytes.
zeros() {
	count=$1
	while [ "$count" -gt 0 ]; do
		printf '\000'
		count=$((count - 1))
	done
}

# craft_header FILE CLASS DATA MACHINE TYPE: writes an ELF header with no
# tables: class 1 or 2, data 1 (little endian) or 2 (big endian).
craft_header() {
	file=$1
	class=$2
	data=$3
	machine=$4
	type=$5
	{
		bytes 127 69 76 70 "$class" "$data" 1 0
		zeros 8
		if [ "$data" = 1 ]; then
			bytes $((type & 255)) $((type >> 8)) $((machine & 255)) $((machine >> 8))
			bytes 1 0 0 0
		else
			bytes $((type >> 8)) $((type & 255)) $((machine >> 8)) $((machine & 255))
			bytes 0 0 0 1
		fi
		if [ "$class" = 2 ]; then
			zeros 24
			zeros 4
			if [ "$data" = 1 ]; then
				bytes 64 0
			else
				bytes 0 64
			fi
			zeros 12
		else
			zeros 12
			zeros 4
			if [ "$data" = 1 ]; then
				bytes 52 0
			else
				bytes 0 52
			fi
			zeros 12
		fi
	} > "$file"
}

object=$fixtures/object.o
program=$fixtures/program
library=$fixtures/libfix.so
static=$fixtures/static

# ---------------------------------------------------------------------------
# -h on the object, the position-independent program, the library and the
# static program.

run "$work/object-h" -h "$object"
expect_equal "object -h status" "$status" 0
expect_match "object -h heading" "$work/object-h" '^ELF Header:$'
expect_match "object -h class" "$work/object-h" '^  Class:                  ELF64$'
expect_match "object -h data" "$work/object-h" '^  Data:                   little-endian$'
expect_match "object -h type" "$work/object-h" '^  Type:                   REL$'
expect_match "object -h machine" "$work/object-h" '^  Machine:                Advanced Micro Devices X86-64$'
expect_match "object -h entry" "$work/object-h" '^  Entry point address:    0x0$'
expect_match "object -h header size" "$work/object-h" '^  Header size:            64$'
expect_match "object -h section headers" "$work/object-h" '^  Section headers:        offset 0x[0-9a-f]+, [0-9]+ entries of 64 bytes$'

run "$work/program-h" -h "$program"
expect_match "program -h type" "$work/program-h" '^  Type:                   DYN$'
expect_match "program -h program headers" "$work/program-h" '^  Program headers:        offset 0x40, [0-9]+ entries of 56 bytes$'

run "$work/library-h" -h "$library"
expect_match "library -h type" "$work/library-h" '^  Type:                   DYN$'

run "$work/static-h" -h "$static"
expect_match "static -h type" "$work/static-h" '^  Type:                   EXEC$'

# The build files look for the machine name in the header of a program.
if "$readelf" -h "$program" | grep -F 'Advanced Micro Devices X86-64' > /dev/null; then
	pass
else
	fail "the build's grep for the machine name finds nothing"
fi

# The entry point of the program is the address of _start.
run "$work/program-s" -s "$program"
entry=$(field "$work/program-h" 1 "Entry" 4)
start=$(awk '$8 == "_start" { print $2; exit }' "$work/program-s")
expect_equal "program entry is _start" "$((entry))" "$((start))"

# ---------------------------------------------------------------------------
# The machine names, from headers laid out byte by byte.

check_machine() {
	name=$1
	class=$2
	data=$3
	machine=$4
	expected=$5
	craft_header "$work/machine-$name" "$class" "$data" "$machine" 2
	run "$work/machine-$name.out" -h "$work/machine-$name"
	expect_equal "machine $name status" "$status" 0
	expect_match "machine $name" "$work/machine-$name.out" "^  Machine:                $expected\$"
}

check_machine i386 1 1 3 'Intel 80386'
check_machine m68k 1 2 4 'MC68000'
check_machine ppc 1 2 20 'PowerPC'
check_machine ppc64 2 2 21 'PowerPC64'
check_machine x86_64 2 1 62 'Advanced Micro Devices X86-64'
check_machine aarch64 2 1 183 'AArch64'
check_machine riscv 2 1 243 'RISC-V'
check_machine unknown 2 1 4660 '0x1234'

expect_match "ELF32 class" "$work/machine-i386.out" '^  Class:                  ELF32$'
expect_match "ELF32 big endian" "$work/machine-ppc.out" '^  Data:                   big-endian$'
expect_match "ELF64 big endian class" "$work/machine-ppc64.out" '^  Class:                  ELF64$'

craft_header "$work/type-core" 2 1 62 4
run "$work/type-core.out" -h "$work/type-core"
expect_match "type CORE" "$work/type-core.out" '^  Type:                   CORE$'

craft_header "$work/type-odd" 2 1 62 5
run "$work/type-odd.out" -h "$work/type-odd"
expect_match "unknown type" "$work/type-odd.out" '^  Type:                   0x5$'

# ---------------------------------------------------------------------------
# -S

run "$work/object-S" -S "$object"
expect_equal "object -S status" "$status" 0
expect_match "object -S heading" "$work/object-S" '^Sections:$'
expect_match "object -S columns" "$work/object-S" '^Nr  Name +Type +Address +Offset +Size +EntSize +Flags +Link +Info +Align$'
S=$work/object-S
expect_equal "object .text type" "$(field "$S" 2 .text 3)" PROGBITS
expect_equal "object .text flags" "$(field "$S" 2 .text 8)" AX
expect_equal "object .text size" "$(field "$S" 2 .text 6)" 0x0000000f
expect_equal "object .text align" "$(field "$S" 2 .text 11)" 1
expect_equal "object .data type" "$(field "$S" 2 .data 3)" PROGBITS
expect_equal "object .data flags" "$(field "$S" 2 .data 8)" WA
expect_equal "object .data size" "$(field "$S" 2 .data 6)" 0x00000010
expect_equal "object .data align" "$(field "$S" 2 .data 11)" 8
expect_equal "object .bss type" "$(field "$S" 2 .bss 3)" NOBITS
expect_equal "object .bss flags" "$(field "$S" 2 .bss 8)" WA
expect_equal "object .bss size" "$(field "$S" 2 .bss 6)" 0x00000010
expect_equal "object .note.test type" "$(field "$S" 2 .note.test 3)" NOTE
expect_equal "object .symtab type" "$(field "$S" 2 .symtab 3)" SYMTAB
expect_equal "object .symtab entry size" "$(field "$S" 2 .symtab 7)" 0x00000018
expect_equal "object .strtab type" "$(field "$S" 2 .strtab 3)" STRTAB
expect_equal "object .shstrtab type" "$(field "$S" 2 .shstrtab 3)" STRTAB
expect_equal "object .rela.text type" "$(field "$S" 2 .rela.text 3)" RELA
expect_equal "object .rela.text flags" "$(field "$S" 2 .rela.text 8)" I
expect_equal "object .rela.text entry size" "$(field "$S" 2 .rela.text 7)" 0x00000018

# A relocation section links to the symbol table and applies to a section.
text_nr=$(field "$S" 2 .text 1)
data_nr=$(field "$S" 2 .data 1)
symtab_nr=$(field "$S" 2 .symtab 1)
expect_equal "object .rela.text link" "$(field "$S" 2 .rela.text 9)" "$symtab_nr"
expect_equal "object .rela.text info" "$(field "$S" 2 .rela.text 10)" "$text_nr"
expect_equal "object .rela.data info" "$(field "$S" 2 .rela.data 10)" "$data_nr"

# A symbol table links to its string table.
strtab_nr=$(field "$S" 2 .strtab 1)
# (The flags column of the symbol table is empty, so its fields are one earlier.)
expect_equal "object .symtab link" "$(field "$S" 2 .symtab 8)" "$strtab_nr"

# The section name table index of the header names the .shstrtab section.
shstrtab_nr=$(field "$S" 2 .shstrtab 1)
expect_match "object section name table" "$work/object-h" "^  Section name table:     $shstrtab_nr\$"

# A name longer than the column is not cut.
expect_equal "long name type" "$(field "$S" 2 .long_name_section_exceeding_20 3)" PROGBITS
expect_equal "long name flags" "$(field "$S" 2 .long_name_section_exceeding_20 8)" A

# The section table of the program.
run "$work/program-S" -S "$program"
P=$work/program-S
expect_equal "program .interp type" "$(field "$P" 2 .interp 3)" PROGBITS
expect_equal "program .interp flags" "$(field "$P" 2 .interp 8)" A
expect_equal "program .text flags" "$(field "$P" 2 .text 8)" AX
expect_equal "program .dynamic type" "$(field "$P" 2 .dynamic 3)" DYNAMIC
expect_equal "program .dynamic flags" "$(field "$P" 2 .dynamic 8)" WA
expect_equal "program .dynamic entry size" "$(field "$P" 2 .dynamic 7)" 0x00000010
expect_equal "program .dynsym type" "$(field "$P" 2 .dynsym 3)" DYNSYM
expect_equal "program .dynsym entry size" "$(field "$P" 2 .dynsym 7)" 0x00000018
expect_equal "program .dynamic link" "$(field "$P" 2 .dynamic 9)" "$(field "$P" 2 .dynstr 1)"
expect_equal "program .dynsym link" "$(field "$P" 2 .dynsym 9)" "$(field "$P" 2 .dynstr 1)"

# ---------------------------------------------------------------------------
# -l

run "$work/program-l" -l "$program"
expect_equal "program -l status" "$status" 0
expect_match "program -l heading" "$work/program-l" '^Segments:$'
expect_match "program -l columns" "$work/program-l" '^Type +Offset +VirtAddr +PhysAddr +FileSize +MemSize +Flags +Align$'
expect_match "program -l sections heading" "$work/program-l" '^Segment sections:$'

# The line after the interpreter row names the interpreter.
interp_next=$(awk '/^INTERP / { getline; print; exit }' "$work/program-l")
expect_equal "program interpreter" "$interp_next" "    interpreter: /lib/ld.so"

# Number the rows of the segment table: the loads are read and execute, and
# read and write.
awk '/^Segments:/ { s = 1; next } /^Segment sections:/ { s = 0 } s && $1 != "Type" && $1 != "interpreter:" { print n++, $1, $7 }' "$work/program-l" > "$work/program-segments"
expect_match "program has a LOAD of R-E" "$work/program-segments" '^[0-9]+ LOAD R-E$'
expect_match "program has a LOAD of RW-" "$work/program-segments" '^[0-9]+ LOAD RW-$'
expect_match "program has an INTERP" "$work/program-segments" '^[0-9]+ INTERP R--$'
expect_match "program has a DYNAMIC" "$work/program-segments" '^[0-9]+ DYNAMIC RW-$'

rx=$(awk '$2 == "LOAD" && $3 == "R-E" { print $1; exit }' "$work/program-segments")
rw=$(awk '$2 == "LOAD" && $3 == "RW-" { print $1; exit }' "$work/program-segments")
rxline=$(printf '%02d' "$rx")
rwline=$(printf '%02d' "$rw")
expect_match ".text is in the R-E load" "$work/program-l" "^  $rxline:.* \\.text( |\$)"
expect_match ".dynamic is in the RW load" "$work/program-l" "^  $rwline:.* \\.dynamic( |\$)"
expect_nomatch ".text is not in the RW load" "$work/program-l" "^  $rwline:.* \\.text( |\$)"

# ---------------------------------------------------------------------------
# -s

run "$work/object-s" -s "$object"
expect_equal "object -s status" "$status" 0
Y=$work/object-s
expect_match "object -s heading" "$Y" "^Symbols in '\\.symtab' \\([0-9]+\\):$"
expect_match "object -s columns" "$Y" '^Num +Value +Size +Type +Bind +Visibility +Section +Name$'
expect_nomatch "object -s has no .dynsym" "$Y" "^Symbols in '\\.dynsym'"

# The count in the heading is the number of rows that follow.
heading_count=$(sed -n "s/^Symbols in '.symtab' (\\([0-9][0-9]*\\)):\$/\\1/p" "$Y")
row_count=$(grep -c -E '^[0-9]+: ' "$Y")
expect_equal "object -s count" "$row_count" "$heading_count"

# f: a global function of the .text section, 13 bytes.
expect_equal "f type" "$(field "$Y" 8 f 4)" FUNC
expect_equal "f bind" "$(field "$Y" 8 f 5)" GLOBAL
expect_equal "f visibility" "$(field "$Y" 8 f 6)" DEFAULT
expect_equal "f section" "$(field "$Y" 8 f 7)" "$text_nr"
expect_equal "f size" "$(field "$Y" 8 f 3)" 13
expect_equal "f value" "$(field "$Y" 8 f 2)" 0x0000000000000000

# hid is hidden and follows f; w is weak.
expect_equal "hid visibility" "$(field "$Y" 8 hid 6)" HIDDEN
expect_equal "hid bind" "$(field "$Y" 8 hid 5)" GLOBAL
expect_equal "hid value" "$(field "$Y" 8 hid 2)" 0x000000000000000d
expect_equal "w bind" "$(field "$Y" 8 w 5)" WEAK
expect_equal "w type" "$(field "$Y" 8 w 4)" FUNC
expect_equal "w value" "$(field "$Y" 8 w 2)" 0x000000000000000e

# d is a global object of the .data section, 16 bytes.
expect_equal "d type" "$(field "$Y" 8 d 4)" OBJECT
expect_equal "d section" "$(field "$Y" 8 d 7)" "$data_nr"
expect_equal "d size" "$(field "$Y" 8 d 3)" 16

# cm is a common symbol, abssym an absolute one, g an undefined one.
expect_equal "cm section" "$(field "$Y" 8 cm 7)" COM
expect_equal "cm size" "$(field "$Y" 8 cm 3)" 8
expect_equal "abssym section" "$(field "$Y" 8 abssym 7)" ABS
expect_equal "abssym value" "$(field "$Y" 8 abssym 2)" 0x0000000000001234
expect_equal "g section" "$(field "$Y" 8 g 7)" UND
expect_equal "g type" "$(field "$Y" 8 g 4)" NOTYPE
expect_equal "g bind" "$(field "$Y" 8 g 5)" GLOBAL

# The local label and the section symbol.
expect_equal "L2 bind" "$(field "$Y" 8 L2 5)" LOCAL
expect_equal "L2 value" "$(field "$Y" 8 L2 2)" 0x000000000000000c
expect_equal "section symbol type" "$(field "$Y" 8 .text 4)" SECTION
expect_equal "section symbol bind" "$(field "$Y" 8 .text 5)" LOCAL
expect_equal "section symbol section" "$(field "$Y" 8 .text 7)" "$text_nr"

# The symbol tables of the library: the dynamic symbols alone, then both.
run "$work/library-dyn" --dyn-syms "$library"
expect_equal "library --dyn-syms status" "$status" 0
expect_match "library --dyn-syms heading" "$work/library-dyn" "^Symbols in '\\.dynsym' \\([0-9]+\\):$"
expect_nomatch "library --dyn-syms has no .symtab" "$work/library-dyn" "^Symbols in '\\.symtab'"
expect_equal "library lf type" "$(field "$work/library-dyn" 8 lf 4)" FUNC
expect_equal "library lf bind" "$(field "$work/library-dyn" 8 lf 5)" GLOBAL
expect_equal "library lf visibility" "$(field "$work/library-dyn" 8 lf 6)" DEFAULT
expect_equal "library g is undefined" "$(field "$work/library-dyn" 8 g 7)" UND

run "$work/library-s" -s "$library"
expect_match "library -s has .dynsym" "$work/library-s" "^Symbols in '\\.dynsym'"
expect_match "library -s has .symtab" "$work/library-s" "^Symbols in '\\.symtab'"

run "$work/library-syms" --syms "$library"
expect_match "library --syms has .dynsym" "$work/library-syms" "^Symbols in '\\.dynsym'"
expect_match "library --syms has .symtab" "$work/library-syms" "^Symbols in '\\.symtab'"

expect_equal "program _start type" "$(field "$work/program-s" 8 _start 4)" FUNC
expect_equal "program _start bind" "$(field "$work/program-s" 8 _start 5)" GLOBAL

# ---------------------------------------------------------------------------
# -r

run "$work/object-r" -r "$object"
expect_equal "object -r status" "$status" 0
R=$work/object-r
expect_match "object -r .rela.text heading" "$R" "^Relocations in '\\.rela\\.text' \\(2, offset 0x[0-9a-f]+\\):$"
expect_match "object -r .rela.data heading" "$R" "^Relocations in '\\.rela\\.data' \\(2, offset 0x[0-9a-f]+\\):$"
expect_match "object -r columns" "$R" '^Offset +Type +Symbol +Addend$'

# The offset in the heading is the file offset of the section.
text_rela_offset=$(sed -n "s/^Relocations in '.rela.text' (2, offset \\(0x[0-9a-f]*\\)):\$/\\1/p" "$R")
expect_equal "object .rela.text offset" "$((text_rela_offset))" "$(($(field "$S" 2 .rela.text 5)))"

# call g: PLT32 at offset 1, addend -4; movq x(%rip): PC32 at offset 8, addend -4.
expect_equal "PLT32 row" "$(awk '$2 == "R_X86_64_PLT32" { print $1, $3, $4 }' "$R")" "0x0000000000000001 g -4"
expect_equal "PC32 row" "$(awk '$2 == "R_X86_64_PC32" { print $1, $3, $4 }' "$R")" "0x0000000000000008 x -4"

# .quad h: a 64 against h at offset 0; .quad L2: a 64 against the .text
# section symbol with the offset of L2 (12) as the addend, at offset 8.
expect_equal "64 rows" "$(awk '$2 == "R_X86_64_64" { print $1, $3, $4 }' "$R")" "0x0000000000000000 h 0
0x0000000000000008 .text 12"

# A relocation table with no addend writes a dash.
run "$work/program-r" -r "$program"
Q=$work/program-r
expect_match "program -r has a jump slot" "$Q" '^0x[0-9a-f]+ +R_X86_64_JUMP_SLOT +g +0$'
expect_match "program -r has a 64 for h" "$Q" '^0x[0-9a-f]+ +R_X86_64_64 +h +0$'
expect_match "program -r heading" "$Q" "^Relocations in '\\.rela\\.plt' \\(1, offset 0x[0-9a-f]+\\):$"

run "$work/static-r" -r "$static"
expect_nomatch "static -r writes no table" "$work/static-r" '^Relocations'

# ---------------------------------------------------------------------------
# -d

run "$work/program-d" -d "$program"
expect_equal "program -d status" "$status" 0
D=$work/program-d
expect_match "program -d heading" "$D" '^Dynamic \([0-9]+\):$'
expect_match "program -d columns" "$D" '^Tag +Value$'
expect_match "program -d needed" "$D" '^NEEDED +libc\.so$'
expect_match "program -d hash" "$D" '^HASH +0x[0-9a-f]+$'
expect_match "program -d symbol entry size" "$D" '^SYMENT +24$'
expect_match "program -d relocation entry size" "$D" '^RELAENT +24$'
expect_equal "program -d last entry" "$(tail -n 1 "$D")" "NULL             0x0"

dyn_count=$(sed -n 's/^Dynamic (\([0-9][0-9]*\)):$/\1/p' "$D")
dyn_rows=$(awk '/^Tag/ { s = 1; next } s { n++ } END { print n }' "$D")
expect_equal "program -d count" "$dyn_rows" "$dyn_count"

run "$work/library-d" -d "$library"
expect_match "library -d soname" "$work/library-d" '^SONAME +libfix\.so$'
expect_match "library -d needed" "$work/library-d" '^NEEDED +libc\.so$'

run "$work/static-d" -d "$static"
expect_equal "static -d status" "$status" 0
expect_nomatch "static -d writes no array" "$work/static-d" '^Dynamic'

# ---------------------------------------------------------------------------
# -n

run "$work/object-n" -n "$object"
expect_equal "object -n status" "$status" 0
expect_match "object -n heading" "$work/object-n" "^Notes in '\\.note\\.test':\$"
expect_match "object -n note" "$work/object-n" '^  owner=ZED type=7 size=4$'

run "$work/program-n" -n "$program"
expect_equal "program -n writes no note" "$(wc -c < "$work/program-n" | tr -d ' ')" 0

# ---------------------------------------------------------------------------
# Option parsing: a bundle, long options, -a, -W.

run "$work/bundle" -hS "$object"
expect_match "-hS has the header" "$work/bundle" '^ELF Header:$'
expect_match "-hS has the sections" "$work/bundle" '^Sections:$'
expect_nomatch "-hS has no symbols" "$work/bundle" '^Symbols'

run "$work/long" --file-header --section-headers "$object"
expect_equal "long options write what -hS writes" "$(cat "$work/long")" "$(cat "$work/bundle")"

run "$work/wide" -W -h "$object"
expect_equal "-W is accepted" "$status" 0
expect_equal "-W changes nothing" "$(cat "$work/wide")" "$(cat "$work/object-h")"

run "$work/all" -a "$program"
run "$work/each" -hSlsrdn "$program"
expect_equal "-a is -hSlsrdn" "$(cat "$work/all")" "$(cat "$work/each")"

run "$work/long-all" --all "$program"
expect_equal "--all is -a" "$(cat "$work/long-all")" "$(cat "$work/all")"

# The parts come out in a fixed order whatever the order of the options.
run "$work/order" -nrdslSh "$program"
expect_equal "the order of the options does not change the output" "$(cat "$work/order")" "$(cat "$work/all")"

run "$work/heading-order" -a "$program"
order=$(awk '/^ELF Header:/ { print "h" } /^Sections:/ { print "S" } /^Segments:/ { print "l" } /^Symbols in / && !s { print "s"; s = 1 } /^Relocations in / && !r { print "r"; r = 1 } /^Dynamic \(/ { print "d" }' "$work/heading-order" | tr -d '\n')
expect_equal "heading order" "$order" hSlsrd

# Usage errors end with status 2.
run "$work/none"
expect_equal "no arguments" "$status" 2
expect_match "no arguments message" "$work/none.err" '^usage: readelf'

run "$work/nopart" "$object"
expect_equal "no part chosen" "$status" 2

run "$work/nofile" -h
expect_equal "no file" "$status" 2

run "$work/badopt" -x "$object"
expect_equal "unknown short option" "$status" 2

run "$work/badlong" --no-such-option "$object"
expect_equal "unknown long option" "$status" 2

run "$work/dashdash" -h -- "$object"
expect_equal "-- ends the options" "$status" 0
expect_match "-- then a file" "$work/dashdash" '^ELF Header:$'

# ---------------------------------------------------------------------------
# Several files, and files that cannot be read.

printf 'this is not an ELF file\n' > "$work/notelf"

run "$work/two" -h "$object" "$static"
expect_equal "two files status" "$status" 0
expect_match "two files, first name" "$work/two" "^File: $object\$"
expect_match "two files, second name" "$work/two" "^File: $static\$"
expect_equal "two files, two headers" "$(grep -c '^ELF Header:$' "$work/two")" 2

run "$work/mixed" -h "$work/notelf" "$program"
expect_equal "a bad file then a good one: status" "$status" 1
expect_equal "a bad file: one line of error" "$(wc -l < "$work/mixed.err" | tr -d ' ')" 1
expect_match "a bad file: the message" "$work/mixed.err" "^readelf: $work/notelf: not a valid ELF file\$"
expect_match "the good file is still written" "$work/mixed" '^  Type:                   DYN$'
expect_equal "only the good file has a header" "$(grep -c '^ELF Header:$' "$work/mixed")" 1

run "$work/missing" -h "$work/no-such-file" "$program"
expect_equal "a missing file: status" "$status" 1
expect_match "a missing file: the message" "$work/missing.err" "^readelf: $work/no-such-file: "
expect_match "the file after a missing one is written" "$work/missing" '^  Type:                   DYN$'

: > "$work/empty"
run "$work/empty.out" -h "$work/empty"
expect_equal "an empty file" "$status" 1

# A write error of the standard output is a failure of the command.
if [ -w /dev/full ]; then
	"$readelf" -a "$object" > /dev/full 2> "$work/full.err"
	expect_equal "output to a full device: status" "$?" 1
fi

# ---------------------------------------------------------------------------
# Values the specifications leave to the file, patched into copies of the
# object byte by byte.

# put FILE OFFSET VALUE WIDTH: writes VALUE as WIDTH little-endian bytes at
# OFFSET of FILE, leaving the rest of the file as it is.
put() {
	put_index=0
	while [ "$put_index" -lt "$4" ]; do
		bytes $((($3 >> (8 * put_index)) & 255)) |
			dd of="$1" bs=1 seek=$(($2 + put_index)) conv=notrunc 2> /dev/null
		put_index=$((put_index + 1))
	done
}

# The bit 0x80000000 of sh_flags is a processor-specific bit: it has no flag
# letter, so it is written as "x" (not as a letter of its own).  The flags of
# the .data section header are the 8 bytes at offset 8 of the header, so the
# bit is the top bit of byte 3.
shoff=$(($(sed -n 's/^  Section headers: *offset \(0x[0-9a-f]*\),.*$/\1/p' "$work/object-h")))
cp "$object" "$work/flag-object"
put "$work/flag-object" $((shoff + data_nr * 64 + 8 + 3)) 128 1
run "$work/flag-object-S" -S "$work/flag-object"
expect_equal "bit 31 of sh_flags status" "$status" 0
expect_equal "bit 31 of sh_flags is x" "$(field "$work/flag-object-S" 2 .data 8)" WAx

# R_X86_64_RELATIVE64 is relocation type 38 of the x86-64 psABI: the first
# relocation of .rela.data (r_info at offset 8 of the entry, the type in its
# low byte) is rewritten from type 1 to type 38.
rela_data_offset=$(($(field "$S" 2 .rela.data 5)))
cp "$object" "$work/reloc-object"
put "$work/reloc-object" $((rela_data_offset + 8)) 38 1
run "$work/reloc-object-r" -r "$work/reloc-object"
expect_equal "type 38 status" "$status" 0
expect_equal "type 38 row" "$(awk '$2 == "R_X86_64_RELATIVE64" { print $1, $3, $4 }' "$work/reloc-object-r")" "0x0000000000000000 h 0"

# ---------------------------------------------------------------------------
# A file with 65300 sections, so that e_shnum is 0 and the count is in the
# size of section 0, and e_shstrndx is SHN_XINDEX and the number is in the
# link of section 0.  Section 1 is a symbol table of two symbols, the second
# a section symbol whose st_shndx is SHN_XINDEX; the table of extended section
# indexes (section 4) holds 65299 (0xff13) for it.  The numbers 65299 and
# above are not reserved values here, because the file has sections that
# many.
#
#   section headers: 64 .. 64 + 65300 * 64 = 4179264
#   symbol table (48 bytes) at 4179264, string table (1 byte) at 4179312,
#   extended index table (8 bytes) at 4179320, name table (41 bytes) at 4179328

big=$work/big-xindex
base=4179264
craft_header "$big" 2 1 62 1
printf '\000' | dd of="$big" bs=1 seek=$((base + 41 + 64 - 1)) conv=notrunc 2> /dev/null
put "$big" 40 64 8
put "$big" 58 64 2
put "$big" 62 65535 2

# Section 0: the number of sections and the section name table.
put "$big" $((64 + 32)) 65300 8
put "$big" $((64 + 40)) 3 4

# Section 1, .symtab: type SYMTAB (2), link to section 2, one local symbol.
put "$big" $((64 + 64 + 0)) 1 4
put "$big" $((64 + 64 + 4)) 2 4
put "$big" $((64 + 64 + 24)) $base 8
put "$big" $((64 + 64 + 32)) 48 8
put "$big" $((64 + 64 + 40)) 2 4
put "$big" $((64 + 64 + 44)) 1 4
put "$big" $((64 + 64 + 56)) 24 8

# Section 2, .strtab: type STRTAB (3), one byte.
put "$big" $((64 + 128 + 0)) 9 4
put "$big" $((64 + 128 + 4)) 3 4
put "$big" $((64 + 128 + 24)) $((base + 48)) 8
put "$big" $((64 + 128 + 32)) 1 8

# Section 3, .shstrtab: type STRTAB (3), 41 bytes.
put "$big" $((64 + 192 + 0)) 17 4
put "$big" $((64 + 192 + 4)) 3 4
put "$big" $((64 + 192 + 24)) $((base + 64)) 8
put "$big" $((64 + 192 + 32)) 41 8

# Section 4, .symtab_shndx: type SYMTAB_SHNDX (18), linked to the symbol table.
put "$big" $((64 + 256 + 0)) 27 4
put "$big" $((64 + 256 + 4)) 18 4
put "$big" $((64 + 256 + 24)) $((base + 56)) 8
put "$big" $((64 + 256 + 32)) 8 8
put "$big" $((64 + 256 + 40)) 1 4
put "$big" $((64 + 256 + 56)) 4 8

# The symbol 1 is a section symbol (type 3) with st_shndx SHN_XINDEX; its
# extended index is 65299.
put "$big" $((base + 24 + 4)) 3 1
put "$big" $((base + 24 + 6)) 65535 2
put "$big" $((base + 56 + 4)) 65299 4

# The names of the sections.
printf '\000.symtab\000.strtab\000.shstrtab\000.symtab_shndx\000' |
	dd of="$big" bs=1 seek=$((base + 64)) conv=notrunc 2> /dev/null

run "$work/big-h" -h "$big"
expect_equal "big -h status" "$status" 0
expect_match "big -h section count" "$work/big-h" '^  Section headers: +offset 0x40, 65300 entries of 64 bytes$'
expect_match "big -h section name table is the link of section 0" "$work/big-h" '^  Section name table: +3$'

run "$work/big-s" -s "$big"
expect_equal "big -s status" "$status" 0
expect_equal "big -s symbol 1 section" "$(field "$work/big-s" 1 1: 7)" 65299

# ---------------------------------------------------------------------------
# The relocation names of the other machines: each fixture (fixtures/reloc/)
# has a call, an absolute word and a PC-relative word; the names come from the
# relocation tables of the ABI specifications, the offsets from the sizes of
# the instructions and data the fixture comments count.

# check_reloc MACHINE SECTION EXPECTED: the rows (offset, type, symbol) of the
# first relocation table of the object (or of the second, for the data).
check_reloc() {
	name=$1
	table=$2
	expected=$3
	run "$work/reloc-$name-$table" -r "$fixtures/reloc-$name.o"
	expect_equal "reloc $name $table status" "$status" 0
	actual=$(awk -v t="'$table'" '
		/^Relocations in / { current = $3 }
		$1 ~ /^0x/ && current == t { print $1, $2, $3 }
	' "$work/reloc-$name-$table" | sed 's/^0x0*\([0-9a-f]\)/0x\1/')
	expect_equal "reloc $name $table rows" "$actual" "$expected"
}

check_reloc i386 .rel.text "0x1 R_386_PC32 g
0x6 R_386_PLT32 h"
check_reloc i386 .rel.data "0x0 R_386_32 x
0x4 R_386_PC32 x"
check_reloc arm64 .rela.text "0x0 R_AARCH64_CALL26 g"
check_reloc arm64 .rela.data "0x0 R_AARCH64_ABS64 x
0x8 R_AARCH64_PREL32 x"
check_reloc riscv64 .rela.text "0x0 R_RISCV_CALL_PLT g"
check_reloc riscv64 .rela.data "0x0 R_RISCV_64 x
0x8 R_RISCV_32_PCREL x"
check_reloc ppc32 .rela.text "0x0 R_PPC_REL24 g"
check_reloc ppc32 .rela.data "0x0 R_PPC_ADDR32 x
0x4 R_PPC_REL32 x"
check_reloc ppc64 .rela.text "0x0 R_PPC64_REL24 g"
check_reloc ppc64 .rela.data "0x0 R_PPC64_ADDR64 x
0x8 R_PPC64_REL32 x"
check_reloc m68k .rela.text "0x2 R_68K_PC32 g
0x8 R_68K_32 g"
check_reloc m68k .rela.data "0x0 R_68K_32 x
0x4 R_68K_PC32 x"

# The build of the Macintosh boot block looks for R_68K in the relocations of
# an m68k object: a file with relocations is found, one without is not.
if "$readelf" -r "$fixtures/reloc-m68k.o" | grep R_68K > /dev/null; then
	pass
else
	fail "grep R_68K finds nothing in the m68k object"
fi
expect_nomatch "x86_64 object has no R_68K" "$work/object-r" 'R_68K'

# A relocation type that is in no table is written as a hexadecimal number:
# type 255 is in none of the seven tables.  The type is the low byte of
# r_info: the 4 low bytes at offset 8 of an entry of a 64-bit table with
# addends, the low byte at offset 4 of an entry of a 32-bit table without them.
for target in object:x86_64 reloc-arm64:arm64 reloc-i386:i386; do
	file=${target%%:*}
	arch=${target##*:}
	run "$work/unknown-$arch-S" -S "$fixtures/$file.o"
	case $arch in
	i386)
		section=.rel.data
		field_offset=4
		field_size=1
		;;
	*)
		section=.rela.data
		field_offset=8
		field_size=4
		;;
	esac
	table_offset=$(($(field "$work/unknown-$arch-S" 2 "$section" 5)))
	cp "$fixtures/$file.o" "$work/unknown-$arch"
	put "$work/unknown-$arch" $((table_offset + field_offset)) 255 "$field_size"
	run "$work/unknown-$arch-r" -r "$work/unknown-$arch"
	expect_equal "unknown type $arch status" "$status" 0
	expect_match "unknown type $arch" "$work/unknown-$arch-r" '^0x[0-9a-f]+ +0xff +[a-z.]+ +[-0-9]+$'
done

# A machine with no table at all writes every type as a number: the e_machine
# of the arm64 object (offset 18) is made 0x1234, and the types 283 (CALL26),
# 257 (ABS64) and 261 (PREL32) of the arm64 table are written as 0x11b, 0x101
# and 0x105.
cp "$fixtures/reloc-arm64.o" "$work/machine-unknown"
put "$work/machine-unknown" 18 4660 2
run "$work/machine-unknown-r" -r "$work/machine-unknown"
expect_equal "unknown machine status" "$status" 0
expect_equal "unknown machine types" "$(awk '$1 ~ /^0x/ { print $2 }' "$work/machine-unknown-r" | tr '\n' ' ')" "0x11b 0x101 0x105 "

# ---------------------------------------------------------------------------
# Damaged files: truncations and overwritten header fields never crash the
# command (the build has the sanitizers on), and the exit status is 0 or 1.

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
		run "$work/cut-$base.out" -a "$work/cut-$base"
		damage_ok "$base truncated to $cut" "$work/cut-$base.out"
		if [ "$cut" -lt 200 ]; then
			cut=$((cut + 1))
		else
			cut=$((cut + 97))
		fi
	done

	# Every byte of the header, the section header of the first section, and
	# a few later bytes overwritten with 0xff.
	offset=0
	while [ "$offset" -lt 128 ]; do
		cp "$source" "$work/hit-$base"
		printf '\377' | dd of="$work/hit-$base" bs=1 seek="$offset" conv=notrunc 2> /dev/null
		run "$work/hit-$base.out" -a "$work/hit-$base"
		damage_ok "$base byte $offset set to 0xff" "$work/hit-$base.out"
		offset=$((offset + 1))
	done
done

if [ "$failures" -ne 0 ]; then
	echo "readelf-test: $failures of $checks checks failed"
	exit 1
fi

echo "checks $checks"
exit 0
