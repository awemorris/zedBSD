#!/bin/sh
# Mutation check of tests/text-character-tools-host-test.sh.
#
#   sh tests/text-character-tools-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of the main.c of wc or cut; the test
# must FAIL (or abort, or time out) for it.  Prints `ID: KILLED` or `ID: SURVIVED`
# and a last line with the count; exits 1 if any mutation survived, did not
# apply or did not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/text-character-tools-mut}
WC_SOURCE=userland/base/wc/main.c
CUT_SOURCE=userland/base/cut/main.c
survived=0
n=0
mkdir -p "$WORK" || exit 2

# mutate ID VARIABLE SOURCE PERL-EXPRESSION: changes a copy of SOURCE and runs the test with VARIABLE naming it.
mutate() {
	id=$1
	variable=$2
	source=$3
	expr=$4
	n=$((n + 1))
	dir="$WORK/$id"
	mkdir -p "$dir"
	cp "$ROOT/$source" "$dir/main.c"
	perl -0pi -e "$expr" "$dir/main.c"
	if cmp -s "$ROOT/$source" "$dir/main.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	env "$variable=$dir/main.c" timeout 300 sh "$ROOT/tests/text-character-tools-host-test.sh" "$dir/work" >"$dir/run.log" 2>&1
	status=$?
	if [ "$status" = 0 ]; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	elif [ "$status" = 2 ]; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
	else
		echo "$id: KILLED"
	fi
}

# W1: a character cut by the end of a read is not put together with the rest.
mutate W1 WC_MAIN "$WC_SOURCE" 's/size != \(size_t\)-2/1/'
# W2: the bytes left of a read are not moved to the start.
mutate W2 WC_MAIN "$WC_SOURCE" 's/\tmemmove\(input->bytes, input->bytes \+ input->position, input->end\);\n//'
# W3: a character cut at the end of the input is one character, not one for each byte.
mutate W3 WC_MAIN "$WC_SOURCE" 's/\t\t\*character = WEOF;\n\t\treturn 1;/\t\t*character = WEOF;\n\t\treturn size == (size_t)-2 ? input->end - input->position : 1;/'
# W4: a wide character takes no column.
mutate W4 WC_MAIN "$WC_SOURCE" 's/width > 0/width > 2/'
# W5: the white space of the locale does not part words.
mutate W5 WC_MAIN "$WC_SOURCE" 's/space = iswspace\(value\);/space = 0;/'
# W6: -m writes the bytes.
mutate W6 WC_MAIN "$WC_SOURCE" 's/options->width, counts->characters\)/options->width, counts->bytes)/'
# W7: the characters are not added to the total.
mutate W7 WC_MAIN "$WC_SOURCE" 's/\t\ttotal\.characters \+= counts\.characters;\n//'
# W8: an input that has ended is read again.
mutate W8 WC_MAIN "$WC_SOURCE" 's/\tif \(ended \|\| failed\)\n\t\treturn 0;\n/\t(void)ended;\n\t(void)failed;\n/'
# W9: the characters are never decoded.
mutate W9 WC_MAIN "$WC_SOURCE" 's/multibyte_input = 1;/multibyte_input = 0;/'
# W10: the words are not counted when -w asks for them.
mutate W10 WC_MAIN "$WC_SOURCE" 's/if \(options->words\) \{/if (options->words > 1) {/'
# W11: the widest line is not followed when -L asks for it.
mutate W11 WC_MAIN "$WC_SOURCE" 's/if \(options->longest\)\n\t\t\tcolumn/if (options->longest > 1)\n\t\t\tcolumn/'
# W12: the reason of a failed read is what errno holds after the decoding.
mutate W12 WC_MAIN "$WC_SOURCE" 's/strerror\(current_input\.error\)/strerror(errno)/g'
# W13: counts that could not be written are no error.
mutate W13 WC_MAIN "$WC_SOURCE" 's/failed = ferror\(stdout\);/failed = 0;/'
# W14: standard input that could not be read is no error.
mutate W14 WC_MAIN "$WC_SOURCE" 's/(standard input: [^\n]*\n\t\t\tstatus = )1/${1}0/'

# C1: -b -n counts characters, not bytes.
mutate C1 CUT_MAIN "$CUT_SOURCE" 's/if \(options->mode == MODE_BYTES\)\n\t\t\tposition = \(unsigned long\)end;\n\t\telse\n\t\t\tposition\+\+;/position++;/'
# C2: -b -n takes a character by its first byte.
mutate C2 CUT_MAIN "$CUT_SOURCE" 's/position = \(unsigned long\)end;/position = (unsigned long)start + 1UL;/'
# C3: the last position of the list is left out.
mutate C3 CUT_MAIN "$CUT_SOURCE" 's/position > options->highest/position >= options->highest/'
# C4: --complement ends the line where the list ends.
mutate C4 CUT_MAIN "$CUT_SOURCE" 's/\tif \(options->complement\)\n\t\treturn;\n\n\t\/\* The largest end/\n\t\/* The largest end/'
# C5: a delimiter of several bytes is skipped by one byte.
mutate C5 CUT_MAIN "$CUT_SOURCE" 's/start = end \+ options->delimiter_length;/start = end + 1U;/'
# C6: the ranges of characters are not parted for --output-delimiter.
mutate C6 CUT_MAIN "$CUT_SOURCE" 's/\t\t\tparted = 1;\n//'
# C7: a delimiter has to be one byte.
mutate C7 CUT_MAIN "$CUT_SOURCE" 's/character_end != length/character_end != length || length != 1/'
# C8: an input that has ended is read again.
mutate C8 CUT_MAIN "$CUT_SOURCE" 's/\tif \(ended \|\| failed\)\n\t\treturn 0;\n/\t(void)ended;\n\t(void)failed;\n/'
# C9: -n is ignored.
mutate C9 CUT_MAIN "$CUT_SOURCE" 's/options->whole = 1;/options->whole = 0;/'
# C10: -c selects bytes.
mutate C10 CUT_MAIN "$CUT_SOURCE" 's/options->mode = MODE_CHARACTERS;/options->mode = MODE_BYTES;/'
# C11: a delimiter of several bytes is found by its first byte alone.
mutate C11 CUT_MAIN "$CUT_SOURCE" 's/options->delimiter_length == 1U/options->delimiter_length >= 1U/'
# C12: lines that could not be written are no error.
mutate C12 CUT_MAIN "$CUT_SOURCE" 's/failed = ferror\(stdout\);/failed = 0;/'
# C13: the reason of a failed read is what errno holds after the line is cut.
mutate C13 CUT_MAIN "$CUT_SOURCE" 's/strerror\(read_error\)/strerror(errno)/g'
# C14: a read that fails is taken for the end of the input.
mutate C14 CUT_MAIN "$CUT_SOURCE" 's/\tfailed = ferror\(stream\);\n\tif \(failed\)\n\t\treturn 0;\n\n\t\/\* Succeeded: every line/\tfailed = 0;\n\tif (failed)\n\t\treturn 0;\n\n\t\/* Succeeded: every line/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
