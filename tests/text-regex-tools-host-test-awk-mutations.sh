#!/bin/sh
# Mutation check of the cases of awk in tests/text-regex-tools-host-test.sh.
#
#   sh tests/text-regex-tools-host-test-awk-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of one of awk's .c files; the test
# must FAIL (or abort, or time out) for it.  Prints `ID: KILLED` or `ID: SURVIVED`
# and a last line with the count; exits 1 if any mutation survived, did not
# apply or did not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/text-regex-tools-awk-mut}
survived=0
n=0
mkdir -p "$WORK" || exit 2

# mutate ID FILE PERL-EXPRESSION: changes FILE in a copy of awk and runs the test with AWK_DIR naming the copy.
mutate() {
	id=$1
	file=$2
	expr=$3
	n=$((n + 1))
	dir="$WORK/$id"
	mkdir -p "$dir/awk" || exit 2
	cp "$ROOT"/userland/base/awk/*.c "$dir/awk/"
	perl -0pi -e "$expr" "$dir/awk/$file"
	if cmp -s "$ROOT/userland/base/awk/$file" "$dir/awk/$file"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	AWK_DIR="$dir/awk" timeout 600 sh "$ROOT/tests/text-regex-tools-host-test.sh" "$dir/work" >"$dir/run.log" 2>&1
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

# A1: a position counted in characters is one character off.
mutate A1 text.c 's/passed < characters && position < length/passed <= characters && position < length/'
# A2: RLENGTH is in bytes.
mutate A2 builtin.c 's/\(double\)matched\)/(double)(match_end - match_start))/'
# A3: RSTART is in bytes.
mutate A3 builtin.c 's/\(double\)\(before \+ 1U\)\);\n\t\tvalue_set_number\(&length/(double)(match_start + 1U));\n\t\tvalue_set_number(&length/'
# A4: %c writes one byte for a number.
mutate A4 builtin.c 's/if \(awk\.multibyte &&/if (0 &&/'
# A5: %c takes the first byte of a string.
mutate A5 builtin.c 's/first_length = text_offset\(string\.text, string\.length, 1\);/first_length = string.length > 0;/'
# A6: the precision counts bytes.
mutate A6 builtin.c 's/length = text_offset\(text, length, \(size_t\)precision\);/length = (size_t)precision;/'
# A7: the width counts bytes.
mutate A7 builtin.c 's/characters = text_count\(text, length\);/characters = length;/'
# A8: index finds t inside a character.
mutate A8 builtin.c 's/if \(bytes \|\| position >= string\.length\)/if (1)/'
# A9: substr takes bytes.
mutate A9 builtin.c 's/if \(!bytes\) \{\n\t\tfirst/if (0) {\n\t\tfirst/'
# A10: length of a string counts bytes.
mutate A10 builtin.c 's/\n\tcount = text_count\(string\.text, string\.length\);/\n\tcount = string.length;/'
# A11: length of the record counts bytes.
mutate A11 builtin.c 's/\n\t\tcount = text_count\(string\.text, string\.length\);/\n\t\tcount = string.length;/'
# A12: the groups of match are in bytes.
mutate A12 gawk.c 's/if \(!bytes\) \{/if (0) {/'
# A13: an empty FS makes each byte a field.
mutate A13 record.c 's/next = text_next\(text, length, index\);/next = index + 1U;/'
# A14: toupper and tolower change ASCII letters only.
mutate A14 builtin.c 's/if \(!bytes\) \{\n\t\tmemset\(&changed/if (0) {\n\t\tmemset(&changed/'
# A15: a partner of another length keeps the old length.
mutate A15 text.c 's/buffer_append\(out, encoded, written\);/buffer_append(out, encoded, end - position);/'
# A16: the end of standard input is remembered after close.
mutate A16 io.c 's/clearerr\(stdin\);/;/'
# A17: every text is taken for one byte to a character.
mutate A17 text.c 's/if \(seen >= 0x80U\)/if (seen > 0xffU)/'
# A18: the locale is taken to have one byte to a character.
mutate A18 main.c 's/awk\.multibyte = 1;/awk.multibyte = 0;/'
# A19: substr starts one character early.
mutate A19 builtin.c 's/passed < start && first < string\.length/passed + 1U < start && first < string.length/'
# A20: substr takes one character too many.
mutate A20 builtin.c 's/passed < length && end < string\.length/passed <= length && end < string.length/'
# A21: substr steps past the end of the string.
mutate A21 builtin.c 's/passed < length && end < string\.length/passed < length/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
