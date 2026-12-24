#!/bin/sh
# Mutation check of tests/libc-locale-default-host-test.sh.
#
#   sh tests/libc-locale-default-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/libc/locale.c or
# src/libc/locale-db.c; the test must FAIL for it.  Prints `Mn: KILLED` or
# `Mn: SURVIVED`/`NOT APPLIED` and a last line with the count; exits 1 if any
# mutation survived or did not apply.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libc-locale-default-mut}
mkdir -p "$WORK" || exit 2
survived=0

# mutate_file ID FILE PERL-EXPRESSION: applies the expression to a copy of
# FILE (locale.c or locale-db.c) and runs the test with the copy in its place.
mutate_file() {
	id=$1
	file=$2
	expr=$3
	mkdir -p "$WORK/$id"
	perl -0pe "$expr" "$ROOT/src/libc/$file" > "$WORK/$id/$file"
	if cmp -s "$ROOT/src/libc/$file" "$WORK/$id/$file"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	locale_c=$ROOT/src/libc/locale.c
	locale_db_c=$ROOT/src/libc/locale-db.c
	if [ "$file" = locale.c ]; then
		locale_c=$WORK/$id/locale.c
	else
		locale_db_c=$WORK/$id/locale-db.c
	fi
	if sh "$ROOT/tests/libc-locale-default-host-test.sh" "$locale_c" "$WORK/$id/work" "$locale_db_c" >"$WORK/$id.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	elif grep -q 'libc-locale-default-host-test: FAIL' "$WORK/$id.log"; then
		echo "$id: KILLED ($(grep -c '^FAIL' "$WORK/$id.log") checks failed)"
	else
		echo "$id: BUILD FAILED"
		survived=$((survived + 1))
	fi
}

# M1: the default of an environment that names no locale is C again.
mutate_file M1 locale.c 's/return value != NULL \? value : "C\.UTF-8";/return value != NULL ? value : "C";/'
# M2: a variable that is set and empty is not passed over.
mutate_file M2 locale.c 's/return value != NULL && value\[0\] != \x27\\0\x27 \? value : NULL;/return value;/'
# M3: POSIX names the UTF-8 locale.
mutate_file M3 locale.c 's/\|\| !strcmp\(name, "POSIX"\)\)\n\t\treturn &locale_c;/)\n\t\treturn &locale_c;\n\tif (!strcmp(name, "POSIX"))\n\t\treturn &locale_utf8;/'
# M4: LANG is read before the variable of the category.
mutate_file M4 locale.c 's/(value = locale_environment_value\()locale_variable_names\[category\](\);\n\tif \(value == NULL\)\n\t\tvalue = locale_environment_value\()"LANG"/$1"LANG"$2locale_variable_names[category]/'
# M5: a usual name is the built-in UTF-8 record, not one of its own.
mutate_file M5 locale-db.c 's/memset\(&loaded, 0, sizeof\(loaded\)\);\n\t\t\(void\)strcpy\(loaded\.name, name\);/return &locale_utf8;\n\t\tmemset(&loaded, 0, sizeof(loaded));\n\t\t(void)strcpy(loaded.name, name);/'
# M6: the end of a name is not checked.
mutate_file M6 locale-db.c 's/if \(name\[0\] != \x27\\0\x27\)\n\t\treturn 0;/if (0)\n\t\treturn 0;/'
# M7: setlocale takes only two spellings of C.UTF-8 as built in.
mutate_file M7 locale.c 's/zed_locale_name_is_c_utf8\(name\) \|\|/!strcmp(name, "C.UTF-8") || !strcmp(name, "C.utf8") ||/'
# M8: the record lookup takes only two spellings of C.UTF-8 as built in.
mutate_file M8 locale-db.c 's/if \(zed_locale_name_is_c_utf8\(name\) \|\|/if (strcmp(name, "C.UTF-8") == 0 || strcmp(name, "C.utf8") == 0 ||/'
# M9: a codeset of C.UTF-8 may be followed by more.
mutate_file M9 locale-db.c 's/length == 0 \|\| name\[2 \+ length\] != \x27\\0\x27/length == 0/'

if [ "$survived" -eq 0 ]; then
	echo "mutations: all killed"
	exit 0
fi
echo "mutations: $survived survived or not applied"
exit 1
