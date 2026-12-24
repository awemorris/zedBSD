#!/bin/sh
# Mutation check of tests/text-character-tools-host-test.sh.
#
#   sh tests/text-character-tools-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of the main.c of wc; the test must
# FAIL (or abort, or time out) for it.  Prints `Mn: KILLED` or `Mn: SURVIVED`
# and a last line with the count; exits 1 if any mutation survived, did not
# apply or did not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/text-character-tools-mut}
WC_SOURCE=userland/base/wc/main.c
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

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
