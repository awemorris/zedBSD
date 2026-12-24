#!/bin/sh
# Mutation check of tests/sh-locale-host-test.sh.
#
#   sh tests/sh-locale-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of a source of userland/base/sh;
# the test must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED`/`NOT
# APPLIED` and a last line with the count; exits 1 if any mutation survived or
# did not apply.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/sh-locale-mut}
mkdir -p "$WORK" || exit 2
survived=0

# mutate ID FILE PERL-EXPRESSION: applies the expression to FILE in a copy of
# the sources and runs the test with the copy.
mutate() {
	id=$1
	file=$2
	expr=$3
	mkdir -p "$WORK/$id/src"
	cp "$ROOT"/userland/base/sh/*.c "$WORK/$id/src/" || exit 2
	perl -0pe "$expr" "$ROOT/userland/base/sh/$file" > "$WORK/$id/src/$file"
	if cmp -s "$ROOT/userland/base/sh/$file" "$WORK/$id/src/$file"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if sh "$ROOT/tests/sh-locale-host-test.sh" "$WORK/$id/src" "$WORK/$id/work" >"$WORK/$id.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	elif grep -q '^sh-locale-host-test: FAIL' "$WORK/$id.log"; then
		echo "$id: KILLED ($(grep -c '^FAIL' "$WORK/$id.log") checks failed)"
	else
		echo "$id: BUILD FAILED"
		survived=$((survived + 1))
	fi
}

# M1: there is room for eight watched variables only, so three LC_ ones are dropped.
mutate M1 vars.c 's/#define VAR_HOOK_MAX 16/#define VAR_HOOK_MAX 8/'
# M2: a name that cannot be selected leaves the categories set before it.
mutate M2 main.c 's/\(void\)setlocale\(LC_ALL, "C"\);\n\t\t\treturn;/return;/'
# M3: LANG wins over LC_ALL.
mutate M3 main.c 's/value = all;/value = lang;/; s/value = lang;(\n\t\tif \(value == NULL \|\| value\[0\] == \x27\\0\x27\)\n\t\t\tvalue = "C\.UTF-8";)/value = all;$1/'
# M4: a change of a locale variable is not followed.
mutate M4 main.c 's/sh_var_hook\("LC_ALL", locale_changed\);/(void)0;/'
# M5: with no locale variable set the shell selects C instead of C.UTF-8.
mutate M5 main.c 's/value = "C\.UTF-8";/value = "C";/'

if [ "$survived" -eq 0 ]; then
	echo "mutations: all killed"
	exit 0
fi
echo "mutations: $survived survived or not applied"
exit 1
