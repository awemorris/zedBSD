#!/bin/sh
# Mutation check of tests/libc-dlfcn-table-host-test.sh.
#
#   sh tests/libc-dlfcn-table-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes how src/libc/dlfcn.c looks at the size of the loader's
# table, in one of dlsym() and dlvsym(); the test must FAIL for it.  Prints
# `Mn: KILLED` or `Mn: SURVIVED` and a last line with the count; exits 1 if any
# mutation survived, did not apply or did not build.
# WORKDIR must not hold an earlier run; nothing is removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/libc-dlfcn-table-mut.XXXXXX")}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
echo "work directory: $WORK"
survived=0
n=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of dlfcn.c, then
# runs the test on that copy.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	dir=$WORK/$id
	mkdir -p "$dir/src/libc"
	cp "$ROOT/src/libc/dlfcn.c" "$dir/src/libc/"
	cp -R "$ROOT/include" "$dir/"
	perl -0pi -e "$expr" "$dir/src/libc/dlfcn.c"
	if cmp -s "$ROOT/src/libc/dlfcn.c" "$dir/src/libc/dlfcn.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if TREE=$dir timeout 300 sh "$ROOT/tests/libc-dlfcn-table-host-test.sh" "$dir/work" >"$dir/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	elif grep -q '^BUILD FAILED' "$dir/run.log"; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL: ' "$dir/run.log") checks failed)"
	fi
}

# The dlsym() of the file comes after dlvsym(): the first place is dlvsym's.

# M1: dlvsym() does not look at the size.
mutate M1 's/__rtld_exports\.struct_size >= needed_size &&/needed_size != 0 \&\&/'
# M2: dlsym() does not either.
mutate M2 's/__rtld_exports\.struct_size >= needed_size\) \{/needed_size != 0) {/'
# M3: dlvsym() wants a table larger than the one with the member.
mutate M3 's/struct_size >= needed_size &&/struct_size > needed_size \&\&/'
# M4: dlsym() does.
mutate M4 's/struct_size >= needed_size\) \{/struct_size > needed_size) {/'
# M5: dlvsym() counts a table that ends where the member starts.
mutate M5 's/needed_size = offsetof\(struct __rtld_exports, dlsym_from\) \+ sizeof\(__rtld_exports\.dlsym_from\);/needed_size = offsetof(struct __rtld_exports, dlsym_from);/'
# M6: dlsym() does.
mutate M6 's/(.*needed_size = offsetof.*?)needed_size = offsetof\(struct __rtld_exports, dlsym_from\) \+ sizeof\(__rtld_exports\.dlsym_from\);/$1needed_size = offsetof(struct __rtld_exports, dlsym_from);/s'

echo "$n mutations, $survived not killed"
[ "$survived" -eq 0 ] || exit 1
exit 0
