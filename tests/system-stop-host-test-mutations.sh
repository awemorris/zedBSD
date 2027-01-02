#!/bin/sh
# Mutation check of tests/system-stop-host-test.c.
#
#   sh tests/system-stop-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of
# src/kern/dev/system-device.c; the case named for it must FAIL.  Every copy is
# built and checked by tests/system-stop-host-test.sh, so the same check of the
# object guards each run.  Prints `NAME: KILLED` or `NAME: SURVIVED` and a
# last line with the count; exits 1 if any mutation survived or did not apply.
# The unmutated copy must PASS first.
#
# No file of the tree is changed and nothing is removed: without a WORKDIR a
# new directory is made under build/tmp each run.  A WORKDIR given by name
# must not exist yet.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	WORK=$1
	mkdir "$WORK" || exit 1
else
	WORK=$(mktemp -d "$ROOT/build/tmp/system-stop-mut.XXXXXX") || exit 1
fi
echo "work directory: $WORK"
SOURCE=src/kern/dev/system-device.c
survived=0
n=0

# run_test NAME FILE: runs the whole test against FILE; its status is the test's.
run_test() {
	SYSTEM_DEVICE_C=$2 sh "$ROOT/tests/system-stop-host-test.sh" "$WORK/$1" >"$WORK/$1.log" 2>&1
}

# mutate ID PERL-EXPRESSION CASE: applies the expression to a copy of the
# source, runs the test, and expects the named case to fail.
mutate() {
	id=$1
	expr=$2
	case_name=$3
	n=$((n + 1))
	mkdir "$WORK/$id.tree" || exit 1
	copy=$WORK/$id.tree/system-device.c
	cp "$ROOT/$SOURCE" "$copy" || exit 1
	perl -0pi -e "$expr" "$copy" || exit 1
	if cmp -s "$ROOT/$SOURCE" "$copy"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if run_test "$id" "$copy"; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	elif grep -q "(case $case_name)" "$WORK/$id.log"; then
		echo "$id: KILLED ($case_name)"
	else
		echo "$id: SURVIVED (failed for another reason; see $WORK/$id.log)"
		survived=$((survived + 1))
	fi
}

run_test base "$ROOT/$SOURCE" || {
	echo "unmutated source fails"
	cat "$WORK/base.log"
	exit 1
}

# A preparation that fails leaves the console as it was.
mutate no-reveal-not-taken 's/kern_text_reveal\(\);(\n\n\t\t\/\* Says why the request)/;$1/' "preparation fails"
# The console is shown only after the line that says why.
mutate reveal-after-not-taken 's/kern_text_reveal\(\);(\n\n\t\t\/\* Says why[^\n]*\n\t\tkern_logf\([^\n]*\n)/;$1\t\tkern_text_reveal();\n/' "preparation fails"
# A power-off that cannot be made leaves the console as it was.
mutate no-reveal-power-off 's/kern_text_reveal\(\);(\n\n#if CONFIG_KERN_THERMAL\n\t\t\/\* In the emergency)/;$1/' "power-off fails"
# The console is shown only after the line that says why.
mutate reveal-after-power-off 's/\t\tkern_text_reveal\(\);\n(\n#if CONFIG_KERN_THERMAL\n\t\t\/\* In the emergency.*?halting instead\\n", error\);\n)/$1\t\tkern_text_reveal();\n/s' "power-off fails"
# The console is shown only on the way back to init: the emergency halts in the dark.
mutate reveal-after-emergency 's/(\t\t\/\* The machine is halted next[^\n]*\n\t\tkern_text_reveal\(\);\n\n)(#if CONFIG_KERN_THERMAL\n.*?#endif\n\n)/$2$1/s' "emergency power-off fails"
# A sleep goes on though init ended.
mutate sleep-after-init-end 's/if \(ended\) \{/if (ended && 0) {/' "sleep after init ended"
# A sleep refused after init ended leaves the mark that one is under way.
mutate sleep-mark-left 's/\t\t__atomic_store_n\(&system_sleeping, 0U, __ATOMIC_RELEASE\);\n(\t\treturn EBUSY;)/$1/' "sleep after init ended"

echo "$n mutations, $survived survived"
[ "$survived" -eq 0 ]
