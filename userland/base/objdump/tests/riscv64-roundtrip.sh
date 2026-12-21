#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Checks the riscv64 decoder of objdump against the assembler, which is a
# separate implementation: a text is assembled, the bytes are disassembled by
# objdump -d, the text that comes out is assembled again, and the two sets of
# bytes must be the same.
#
# usage: sh riscv64-roundtrip.sh AS OBJDUMP PAIRS ENCODER-TESTS WORK-DIRECTORY
#
# The texts are those of the instruction tables of the assembler's encoder
# tests (ENCODER-TESTS, the C file) and the expected texts of the table of
# pairs, without the branches and addresses written as a number or a label,
# which the assembler turns into relocations or does not read, and without the
# words written as data.  The texts of the encoder tests must all be accepted by
# the assembler; a text of the table of pairs that the assembler does not know
# (it knows only some of the instructions, and not the compressed names, the
# control and status registers or the fused multiply-add) is counted and left
# out.  The compressed rows of the table are written as the instructions they
# expand to, so they go round as 32-bit instructions.
#
# The last line printed is "roundtrip N" with the number of texts that went
# round, when every one of them came back as the same bytes.
#

set -u

as=$1
objdump=$2
pairs=$3
encoder_tests=$4
work=$5/roundtrip-riscv64
rm -rf "$work"
mkdir -p "$work"

# The texts of the encoder tests: the first string of each row of the instruction tables.
awk '
	/^static const struct rv_vector [a-z_0-9]*\[\] = \{/ { in_table = 1; next }
	/^};/ { in_table = 0; next }
	in_table && /^\t\{ "/ {
		line = $0
		sub(/^\t\{ "/, "", line)
		sub(/", 0x.*$/, "", line)
		print line
	}
' "$encoder_tests" > "$work/encoder-texts.all"

# The expected texts of the table of pairs.
awk -F'\t' '/^[^#]/ && $2 != "" { print $2 }' "$pairs" > "$work/pairs-texts.all"

# Leaves out what the assembler cannot round-trip: a label, an address and a symbol.
filter() {
	grep -v -e '@' -e foo -e '^\.' -e ' [0-9][fb]$' -e ' 0x[0-9a-f]*$' "$1" | sort -u
}

filter "$work/encoder-texts.all" > "$work/encoder-texts"
filter "$work/pairs-texts.all" > "$work/pairs-texts"

failures=0
refused=0

# The most texts of the table of pairs the assembler may refuse.
refused_limit=107

# Takes each text alone: assembles it, and keeps it when the assembler accepts it.
: > "$work/accepted"
while IFS= read -r text; do
	printf '%s\n' "$text" > "$work/one.s"
	if "$as" --target=riscv64 -o "$work/one.o" "$work/one.s" > /dev/null 2>&1; then
		printf '%s\n' "$text" >> "$work/accepted"
	else
		refused=$((refused + 1))
		if grep -qxF -e "$text" "$work/encoder-texts"; then
			echo "FAIL: the assembler refuses a text of its own tests: $text"
			failures=$((failures + 1))
		fi
	fi
done < "$work/encoder-texts"

while IFS= read -r text; do
	printf '%s\n' "$text" > "$work/one.s"
	if "$as" --target=riscv64 -o "$work/one.o" "$work/one.s" > /dev/null 2>&1; then
		printf '%s\n' "$text" >> "$work/accepted"
	else
		refused=$((refused + 1))
	fi
done < "$work/pairs-texts"

# The words of the table of pairs against what the assembler makes of their texts: the word of each row, which was
# written apart from the decoder, must be what the assembler writes for the text of the row.
awk -F'\t' '/^[^#]/ && $2 != "" && length($1) == 8 {
	word = $1
	little = substr(word, 7, 2) substr(word, 5, 2) substr(word, 3, 2) substr(word, 1, 2)
	print little "\t" $2
}' "$pairs" > "$work/pairs-words"

matched=0
while IFS="	" read -r little text; do
	case "$text" in
	*@* | *foo* | .* | *\ [0-9][fb] | *\ 0x[0-9a-f]*) continue ;;
	esac

	printf '%s\n' "$text" > "$work/one.s"
	if "$as" --target=riscv64 -o "$work/one.o" "$work/one.s" > /dev/null 2>&1; then
		made=$("$objdump" -s "$work/one.o" | awk '/^[0-9a-f]+  /{ print $2; exit }')
		if [ "$made" != "$little" ]; then
			echo "FAIL: the assembler makes $made for '$text', the table has $little"
			failures=$((failures + 1))
		else
			matched=$((matched + 1))
		fi
	fi
done < "$work/pairs-words"

sort -u "$work/accepted" > "$work/first.s"
accepted=$(wc -l < "$work/first.s" | tr -d ' ')

# Assembles every accepted text, one instruction a line, and disassembles the object.
if ! "$as" --target=riscv64 -o "$work/first.o" "$work/first.s" > "$work/first.log" 2>&1; then
	cat "$work/first.log"
	echo "roundtrip: FAIL (assembling the accepted texts together)"
	exit 1
fi

"$objdump" -d "$work/first.o" > "$work/first.dump"

# The text of each instruction row of the listing.
awk -F'\t' '/^    [0-9a-f]+:\t/ && $3 != "" { print $3 }' "$work/first.dump" > "$work/second.s"

lines=$(wc -l < "$work/second.s" | tr -d ' ')
if [ "$lines" != "$accepted" ]; then
	echo "FAIL: $accepted instructions went in and $lines came out of the listing"
	failures=$((failures + 1))
fi

# Assembles the text that came out, and compares the sections of the two objects.
if ! "$as" --target=riscv64 -o "$work/second.o" "$work/second.s" > "$work/second.log" 2>&1; then
	cat "$work/second.log"
	echo "roundtrip: FAIL (assembling the disassembly)"
	exit 1
fi

"$objdump" -s "$work/first.o" | sed 1,2d > "$work/first.sections"
"$objdump" -s "$work/second.o" | sed 1,2d > "$work/second.sections"
if ! cmp -s "$work/first.sections" "$work/second.sections"; then
	echo "FAIL: the bytes of the second assembly differ from the first"
	diff "$work/first.sections" "$work/second.sections" | head -20
	failures=$((failures + 1))
fi

if [ "$refused" -gt "$refused_limit" ]; then
	echo "roundtrip: FAIL (the assembler refused $refused texts, more than the $refused_limit it refused before)"
	exit 1
fi

if [ "$failures" -ne 0 ]; then
	echo "roundtrip: FAIL ($failures problems; $accepted texts, $refused refused by the assembler)"
	exit 1
fi

echo "assembler refused $refused texts of the table of pairs (it does not know those instructions); it made the word of $matched rows"
echo "roundtrip $accepted"
exit 0
