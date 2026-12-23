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

# Leaves out what the decoder does not cover and what the assembler cannot round-trip:
# a prefix word, alone in its statement (it becomes the prefix of the text after it) or
# before an instruction (the listing has it as a byte of its own, or as a part of the
# instruction in another place), a repeat prefix that has no meaning or two places, the
# instructions the decoder does not know, and a branch, which comes out with an address,
# also one to a numeric label.
filter() {
	grep -v -E \
	    -e '^(data16|addr32|rex64|[c-gs]s)( |$)' -e '^(lock|repn?[ez]?)$' -e '^(repne ret|repz bsfw )' \
	    -e '^(prefetch|prefetchwt1|crc32[bwlq]?|movbe[wlq]?|lar[wlq]?|lsl[wlq]?) ' -e '^endbr' "$1" |
	    grep -v -e '@' -e foo -e '^\.' \
	    -e '^j[a-z]* [0-9]' -e '^call [0-9]' -e '^loop' -e '^jrcxz' \
	    -e ' [0-9]*[bf]$' -e ' 0x[0-9a-f]*$' | sort -u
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
awk -F'\t' '/^    [0-9a-f]+:\t/ && $3 != "" { print $3 }' "$work/first.dump" > "$work/second.s"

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

# Writes one line for each instruction of a listing: the bytes, those of a second
# row included, a tab and the text.
instructions() {
	awk -F'\t' '
		/^    [0-9a-f]+:\t/ {
			if ($3 != "" && bytes != "") {
				print bytes "\t" text
				bytes = ""
			}
			if ($3 != "")
				text = $3
			bytes = bytes " " $2
			gsub(/ +/, " ", bytes)
			sub(/ $/, "", bytes)
		}
		END { if (bytes != "") print bytes "\t" text }
	' "$1"
}

"$objdump" -d "$work/second.o" > "$work/second.dump"
instructions "$work/first.dump" > "$work/first.list"
instructions "$work/second.dump" > "$work/second.list"

# Compares the two lists line by line.  The targets of the comments after a RIP-relative
# operand move with the lengths, so the comments are left out.  Prints each difference
# of text or bytes.
paste "$work/first.list" "$work/second.list" | awk -F'\t' '
	{
		first_text = $2
		second_text = $4
		sub(/  # .*$/, "", first_text)
		sub(/  # .*$/, "", second_text)
		if (first_text != second_text) {
			print "FAIL: \"" first_text "\" came back as \"" second_text "\""
			next
		}
		if ($1 != $3)
			print "FAIL: \"" first_text "\" has the bytes" $1 " and came back as" $3
	}
' > "$work/compared"
problems=$(wc -l < "$work/compared" | tr -d ' ')
if [ "$problems" -ne 0 ]; then
	head -20 "$work/compared"
	failures=$((failures + problems))
fi

# Reports the problems counted above.
if [ "$failures" -ne 0 ]; then
	echo "roundtrip: FAIL ($failures problems; $accepted texts, $refused refused by the assembler)"
	exit 1
fi

echo "assembler refused $refused texts of the table of pairs (it does not know those instructions)"
echo "roundtrip $accepted"
exit 0
