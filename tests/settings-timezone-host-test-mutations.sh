#!/bin/sh
# Mutation check of tests/settings-timezone-host-test.c.
#
#   sh tests/settings-timezone-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of Settings' timezone.c; the test
# must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a last line with
# the count; exits 1 if any mutation survived, did not apply or did not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/settings-timezone-mut}
SRC=userland/desktop/settings/timezone.c
survived=0
n=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of timezone.c and runs the test on it.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	dir=$WORK/$id
	mkdir -p "$dir/userland/desktop/settings" "$dir/tests" "$dir/build/tmp"
	cp "$ROOT/userland/desktop/settings/timezone.h" "$dir/userland/desktop/settings/timezone.h"
	cp "$ROOT/$SRC" "$dir/$SRC"
	cp "$ROOT/tests/settings-timezone-host-test.c" "$dir/tests/"
	perl -0pi -e "$expr" "$dir/$SRC"
	if cmp -s "$ROOT/$SRC" "$dir/$SRC"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! (cd "$dir" && cc -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -DTEST_DIRECTORY="\"build/tmp/zone\"" -DSE_TIMEZONE_FILE="\"build/tmp/zone/timezone\"" \
	    $SRC tests/settings-timezone-host-test.c -o test) >"$dir/build.log" 2>&1; then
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

# M1: a dot is allowed and a parent step is not looked for (the dot is outside the allowed bytes, so the check for ".." alone cannot be seen to matter).
mutate M1 's/if \(strstr\(name, "\.\."\) != NULL\)\n\t\treturn 0;//; s/c == \x27\/\x27 \|\| c == \x27_\x27/c == \x27.\x27 || c == \x27_\x27/'
# M2: an empty component is allowed.
mutate M2 's/if \(strstr\(name, "\/\/"\) != NULL\)\n\t\treturn 0;//'
# M3: the longest name is one byte too long.
mutate M3 's/length > SE_TIMEZONE_NAME_MAX\)/length > SE_TIMEZONE_NAME_MAX + 1U)/'
# M4: an absolute path is allowed.
mutate M4 's/name\[0\] == \x27\/\x27 \|\| //'
# M5: a space is allowed.
mutate M5 's/c == \x27\/\x27 \|\| c == \x27_\x27/c == \x27 \x27 || c == \x27_\x27/'
# M6: the carriage return is left on the name.
mutate M6 's/if \(length > 0U && line\[length - 1U\] == \x27\\r\x27\)\n\t\tline\[--length\] = \x27\\0\x27;//'
# M7: the line feed is left on the name.
mutate M7 's/if \(length > 0U && line\[length - 1U\] == \x27\\n\x27\)\n\t\tline\[--length\] = \x27\\0\x27;//'
# M8: a name the rule refuses is read.
mutate M8 's/if \(!valid\)\n\t\treturn 0;//'
# M9: Japanese suggests Seoul.
mutate M9 's/"Asia\/Tokyo",\n\t"Europe\/Paris"/"Asia\/Seoul",\n\t"Europe\/Paris"/'
# M10: a west offset loses its sign.
mutate M10 's/sign = \x27-\x27;/sign = \x27+\x27;/'
# M11: Tokyo is at UTC+8.
mutate M11 's/"Tokyo", 540/"Tokyo", 480/'
# M12: Cairo is listed in Europe.
mutate M12 's/SE_TIMEZONE_AFRICA, "Cairo"/SE_TIMEZONE_EUROPE, "Cairo"/'
# M13: the caller's room is not looked at.
mutate M13 's/if \(length \+ 1U > size\)\n\t\treturn 0;//'
# M14: the minutes are cut at 30 instead of 60.
mutate M14 's/magnitude % 60/magnitude % 30/'
# M15: Seoul is offered under Tokyo's name.
mutate M15 's/"Asia\/Seoul", SE_TIMEZONE_ASIA/"Asia\/Tokyo", SE_TIMEZONE_ASIA/'
# M16: a language number outside the six is not refused.
mutate M16 's/if \(\(size_t\)language >= sizeof\(timezone_guesses\) \/ sizeof\(timezone_guesses\[0\]\)\)\n\t\treturn "UTC";//'
# M17: a name the table does not hold is found.
mutate M17 's/(se_timezone_find\(\n\tconst char \*name\)\n\{\n\tint i;\n\tint same;\n)/${1}\n\tif (name[0] == \x27A\x27)\n\t\treturn 0;\n/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
