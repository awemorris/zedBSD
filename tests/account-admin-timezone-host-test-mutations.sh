#!/bin/sh
# Mutation check of tests/account-admin-timezone-host-test.c.
#
#   sh tests/account-admin-timezone-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of account-admin's edit.c or
# main.c; the test must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED`
# and a last line with the count; exits 1 if any mutation survived, did not
# apply or did not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/account-admin-timezone-mut}
survived=0
n=0

# mutate ID FILE PERL-EXPRESSION: applies the expression to a copy of FILE
# (edit.c or main.c) in a copy of the tree the test needs, then runs the test.
mutate() {
	id=$1
	file=$2
	expr=$3
	n=$((n + 1))
	dir=$WORK/$id
	mkdir -p "$dir/userland/base" "$dir/tests" "$dir/build/tmp"
	cp -R "$ROOT/userland/base/account-admin" "$ROOT/userland/base/common" \
	    "$ROOT/userland/base/login" "$ROOT/userland/base/passkey" "$dir/userland/base/"
	cp "$ROOT/tests/account-admin-timezone-host-test.c" "$dir/tests/"
	target=$dir/userland/base/account-admin/$file
	cp "$ROOT/userland/base/account-admin/$file" "$target"
	perl -0pi -e "$expr" "$target"
	if cmp -s "$ROOT/userland/base/account-admin/$file" "$target"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! (cd "$dir" && cc -std=gnu11 -D_GNU_SOURCE -O1 -Wall -Wextra \
	    -I. -I"$ROOT/include" -Iuserland/base \
	    -DACCOUNT_SHADOW_LOCK="\"$dir/shadow.lock\"" \
	    userland/base/account-admin/edit.c userland/base/common/account.c \
	    userland/base/login/verify.c userland/base/passkey/record.c \
	    tests/account-admin-timezone-host-test.c -o test -lcrypt) >"$dir/build.log" 2>&1; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	if (cd "$dir" && timeout 60 ./test) >"$dir/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL: ' "$dir/run.log") checks failed)"
	fi
}

# M1: a dot is allowed and a parent step is not looked for (the dot is outside
# the allowed bytes, so the check for ".." alone cannot be seen to matter).
mutate M1 edit.c 's/if \(strstr\(zone, "\.\."\) != NULL\)\n\t\treturn 0;//; s/c == \x27\/\x27 \|\| c == \x27_\x27/c == \x27.\x27 || c == \x27_\x27/'
# M2: an empty component is allowed in the name.
mutate M2 edit.c 's/if \(strstr\(zone, "\/\/"\) != NULL\)\n\t\treturn 0;//'
# M3: the longest name is one byte too long.
mutate M3 edit.c 's/#define EDIT_ZONE_MAX\t\t\t64U/#define EDIT_ZONE_MAX\t\t\t65U/'
# M4: an absolute path is allowed.
mutate M4 edit.c 's/zone\[0\] == \x27\/\x27 \|\| //'
# M5: a space is allowed in the name.
mutate M5 edit.c 's/c == \x27\/\x27 \|\| c == \x27_\x27/c == \x27 \x27 || c == \x27_\x27/'
# M6: the file is written with mode 0600.
mutate M6 main.c 's/(admin_write\(ADMIN_TIMEZONE_FILE, )0644/${1}0600/'
# M7: the line has no line end.
mutate M7 main.c 's/(char line\[80\];.*?)"%s\\n"/${1}"%s"/s'
# M8: the request is not dispatched to the time zone's writer.
mutate M8 main.c 's/if \(request->operation == ADMIN_SYSTEM_TIMEZONE\) \{\n\t\treason = admin_system_timezone\(request\);\n\t\taccount_files_unlock\(\);\n\t\treturn reason;\n\t\}//'
# M9: root's request is read as the language.
mutate M9 edit.c 's/request->operation = ADMIN_SYSTEM_TIMEZONE;/request->operation = ADMIN_SYSTEM_LANGUAGE;/'
# M10: root's request takes more than one value.
mutate M10 edit.c 's/count == 2U && strcmp\(lines\[0\], "system-timezone"\)/count >= 2U \&\& strcmp(lines[0], "system-timezone")/'
# M11: the operation's word is wrong.
mutate M11 edit.c 's/"system-timezone"\n\};/"system-zone"\n};/'
# M12: root's request does not check the name.
mutate M12 edit.c 's/if \(!admin_timezone_valid\(lines\[1\]\)\)\n\t\t\treturn ADMIN_BAD_REQUEST;//'
# M13: the name is written without being replaced atomically-sized (the line is cut short).
mutate M13 main.c 's/\(size_t\)written\);\n\tif \(error != 0\)\n\t\treturn ADMIN_FAILED;\n\n\t\/\* Succeeded: the programs/(size_t)written - 1U);\n\tif (error != 0)\n\t\treturn ADMIN_FAILED;\n\n\t\/* Succeeded: the programs/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
