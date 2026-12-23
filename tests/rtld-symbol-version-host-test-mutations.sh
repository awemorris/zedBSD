#!/bin/sh
# Mutation check of tests/rtld-symbol-version-host-test.sh.
#
#   sh tests/rtld-symbol-version-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/rtld/rtld.c; the test must
# FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a last line with the
# count; exits 1 if any mutation survived, did not apply or did not build.
# WORKDIR must not hold an earlier run; nothing is removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/rtld-symbol-version-mut.XXXXXX")}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
echo "work directory: $WORK"
survived=0
n=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of the loader's
# source, then runs the test on that copy.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	dir=$WORK/$id
	mkdir -p "$dir/src"
	cp -R "$ROOT/src/rtld" "$dir/src/"
	cp -R "$ROOT/include" "$dir/"
	perl -0pi -e "$expr" "$dir/src/rtld/rtld.c"
	if cmp -s "$ROOT/src/rtld/rtld.c" "$dir/src/rtld/rtld.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if TREE=$dir timeout 300 sh "$ROOT/tests/rtld-symbol-version-host-test.sh" "$dir/work" >"$dir/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	elif grep -q '^BUILD FAILED' "$dir/run.log"; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL: ' "$dir/run.log") checks failed)"
	fi
}

# M1: a definition without a version never serves a reference to a version.
mutate M1 's/return symbol_name->unversioned;/return NULL;/'
# M2: one in an object that dlopen() brought in serves it as well.
mutate M2 's/if \(!object->startup\)\n\t\treturn NULL;//'
# M3: only an object without a version table has definitions without a version.
mutate M3 's/\(object->versym == NULL \|\| object->versym\[index\] <= VER_NDX_GLOBAL\)/object->versym == NULL/'
# M4: only an object with a version table has them.
mutate M4 's/\(object->versym == NULL \|\| object->versym\[index\] <= VER_NDX_GLOBAL\)/object->versym != NULL \&\& object->versym[index] <= VER_NDX_GLOBAL/'
# M5: a definition of another version is taken for one without a version.
mutate M5 's/ &&\n\t    \(object->versym == NULL \|\| object->versym\[index\] <= VER_NDX_GLOBAL\)\)/)/'
# M6: a definition without a version comes before the version in the same object.
mutate M6 's/\t\twanted->unversioned = symbol;/\t\treturn symbol;/'
# M7: the program's definition does not serve an address.
mutate M7 's/lookup_for_reference\(main_object, &symbol_name, required_version\)/lookup_in_object_hashed(main_object, &symbol_name, required_version)/'
# M8: a library's or a preloaded object's does not.
mutate M8 's/lookup_for_reference\(object, &symbol_name, required_version\)/lookup_in_object_hashed(object, &symbol_name, required_version)/'
# M9: the program's definition does not serve a thread-local reference.
mutate M9 's/lookup_for_reference\(main_object, &symbol_name, version\)/lookup_in_object_hashed(main_object, \&symbol_name, version)/'
# M10: a preloaded object's does not.
mutate M10 's/lookup_for_reference\(candidate, &symbol_name, version\)/lookup_in_object_hashed(candidate, \&symbol_name, version)/'

echo "$n mutations, $survived not killed"
[ "$survived" -eq 0 ] || exit 1
exit 0
