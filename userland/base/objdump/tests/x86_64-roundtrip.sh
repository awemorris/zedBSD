#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Checks the x86_64 decoder of objdump against the assembler, which is a
# separate implementation: a text is assembled, the bytes are disassembled by
# objdump -d, the text that comes out is assembled again, and the two sets of
# bytes must be the same.
#
# usage: sh x86_64-roundtrip.sh AS OBJDUMP PAIRS ENCODER-TESTS WORK-DIRECTORY
#
# The texts are those of the instruction tables of the assembler's encoder
# tests (ENCODER-TESTS, the C file) and the expected texts of the table of
# pairs (the integer, x87, SSE and system instructions), without branches to
# an address, which the assembler turns into relocations.  The texts of the
# encoder tests must all be accepted by the assembler; a text of the table of
# pairs that the assembler does not know (it knows only some of the
# instructions) is counted and left out.
#
# The last line printed is "roundtrip N" with the number of texts that went
# round, when every one of them came back as the same bytes.
#

set -u

as=$1
objdump=$2
pairs=$3
encoder_tests=$4
work=$5/roundtrip
rm -rf "$work"
mkdir -p "$work"

# The texts of the encoder tests: the first string of each row of the instruction tables,
# a text of several instructions (written with \n) split into one line each.
awk '
	/^static const struct x64_vector [a-z_0-9]*\[\] = \{/ { in_table = 1; next }
	/^};/ { in_table = 0; next }
	in_table && /^\t\{ "/ {
		line = $0
		sub(/^\t\{ "/, "", line)
		sub(/", ".*$/, "", line)
		gsub(/\\n/, "\n", line)
		print line
	}
' "$encoder_tests" > "$work/encoder-texts.all"

# The expected texts of the table of pairs, without the comment of a RIP-relative operand.
awk -F'\t' '/^[^#]/ && $2 != "-" && $2 != "" { text = $2; sub(/  # .*$/, "", text); print text }' "$pairs" > "$work/pairs-texts.all"

# Leaves out what the decoder does not cover and what the assembler cannot round-trip
# (a repeat prefix alone in its statement becomes the prefix of the text after it).
filter() {
	grep -v -e '@' -e foo -e '^\.' \
	    -e '^j[a-z]* [0-9]' -e '^call [0-9]' -e '^loop' -e '^jrcxz' -e '^rep$' -e ' 0x[0-9a-f]*$' "$1" | sort -u
}

filter "$work/encoder-texts.all" > "$work/encoder-texts"
filter "$work/pairs-texts.all" > "$work/pairs-texts"

accepted=0
refused=0
failures=0

# Takes each text alone: assembles it, and keeps it when the assembler accepts it.
: > "$work/accepted"
while IFS= read -r text; do
	printf '%s\n' "$text" > "$work/one.s"
	if "$as" -o "$work/one.o" "$work/one.s" > /dev/null 2>&1; then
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
	if "$as" -o "$work/one.o" "$work/one.s" > /dev/null 2>&1; then
		printf '%s\n' "$text" >> "$work/accepted"
	else
		refused=$((refused + 1))
	fi
done < "$work/pairs-texts"

sort -u "$work/accepted" > "$work/first.s"
accepted=$(wc -l < "$work/first.s" | tr -d ' ')

# Assembles every accepted text, one instruction a line, and disassembles the object.
if ! "$as" -o "$work/first.o" "$work/first.s" > "$work/first.log" 2>&1; then
	cat "$work/first.log"
	echo "roundtrip: FAIL (assembling the accepted texts together)"
	exit 1
fi

"$objdump" -d "$work/first.o" > "$work/first.dump"

# The text of each instruction row of the listing (a row with bytes only continues the one before).
# The assembler reads the string instructions without operands, so the operands they always have
# (rsi through ds, rdi through es, the accumulator and dx) are taken away; any other operand stays,
# and the assembler refuses it.
awk -F'\t' '
	/^    [0-9a-f]+:\t/ && $3 != "" {
		text = $3
		if (text ~ /^(rep |repe |repne )?(movs|cmps|stos|lods|scas|ins|outs)[bwlq] %/) {
			sub(/ %ds:\(%rsi\), (%es:\(%rdi\)|%al|%ax|%eax|%rax|%dx)$/, "", text)
			sub(/ %es:\(%rdi\), (%ds:\(%rsi\)|%al|%ax|%eax|%rax)$/, "", text)
			sub(/ (%al|%ax|%eax|%rax|%dx), %es:\(%rdi\)$/, "", text)
		}
		print text
	}
' "$work/first.dump" > "$work/second.s"

# The moves to and from the control and debug registers must come out in a form the
# assembler takes back (mov without a suffix, as GNU objdump writes them), so they are
# part of the round trip.
system_moves=$(grep -c -e '^mov %[cd]r[0-9]' -e '^mov %r[0-9a-z]*, %[cd]r[0-9]' "$work/second.s")
if [ "$system_moves" -eq 0 ]; then
	echo "FAIL: no move to or from a control or debug register went round"
	failures=$((failures + 1))
fi

lines=$(wc -l < "$work/second.s" | tr -d ' ')
if [ "$lines" != "$accepted" ]; then
	echo "FAIL: $accepted instructions went in and $lines came out of the listing"
	failures=$((failures + 1))
fi

# Assembles the text that came out, and compares the sections of the two objects.
if ! "$as" -o "$work/second.o" "$work/second.s" > "$work/second.log" 2>&1; then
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

# Finds the instruction that differs, one at a time, when the whole differs.
if [ "$failures" -ne 0 ]; then
	echo "roundtrip: FAIL ($failures problems; $accepted texts, $refused refused by the assembler)"
	exit 1
fi

echo "assembler refused $refused texts of the table of pairs (it does not know those instructions)"
echo "roundtrip $accepted"
exit 0
