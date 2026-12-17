#!/bin/sh
# Mutation check of tests/kl-text-closed-host-test.c.
#
#   sh tests/kl-text-closed-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of libkeiland's text.c; the test
# must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a last line
# with the count; exits 1 if any mutation survived, did not apply or did not
# build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/kl-text-closed-mut}
SRC=userland/desktop/libkeiland/ui/text.c
survived=0
n=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of text.c and runs the test on it.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	dir=$WORK/$id
	mkdir -p "$dir"
	cp "$ROOT/$SRC" "$dir/text.c"
	perl -0pi -e "$expr" "$dir/text.c"
	if cmp -s "$ROOT/$SRC" "$dir/text.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! (cd "$ROOT" && KL_TEXT_C=$dir/text.c sh tests/kl-text-closed-host-test.sh "$dir/out") >"$dir/run.log" 2>&1; then
		if grep -q '^FAIL (build)' "$dir/run.log"; then
			echo "$id: DID NOT BUILD"
			survived=$((survived + 1))
		else
			echo "$id: KILLED"
		fi
	else
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	fi
}

# M1: no guard (the crash of BUG-957: text_slot without a cache).
mutate M1 's/\tif \(text->cache == NULL \|\| text->faces\[0\]\.face == NULL\)\n\t\treturn NULL;\n//'
# M2: the guard after the emoji font is tried (a font opened into a closed text, which is never closed).
mutate M2 's/(\tif \(text->cache == NULL \|\| text->faces\[0\]\.face == NULL\)\n\t\treturn NULL;\n)(.*?)(\t\/\* The key: glyph)/$2$1\n$3/s'
# M3: the guard is true only for a text with a cache but no main face (not the closed or failed one).
mutate M3 's/text->cache == NULL \|\| text->faces\[0\]\.face == NULL/text->cache != NULL \&\& text->faces[0].face == NULL/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
