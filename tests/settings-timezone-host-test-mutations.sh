#!/bin/sh
# Mutation check of tests/settings-timezone-host-test.c.
#
#   sh tests/settings-timezone-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of Settings' timezone.c or
# page-date-time.c; the test must FAIL for it.  Prints `Mn: KILLED` or
# `Mn: SURVIVED` and a last line with the count; exits 1 if any mutation
# survived, did not apply or did not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/settings-timezone-mut}
ZONE=userland/desktop/settings/timezone.c
PAGE=userland/desktop/settings/page-date-time.c
survived=0
n=0

# mutate ID TARGET PERL-EXPRESSION: applies the expression to a copy of TARGET and runs the test on it.
mutate() {
	id=$1
	target=$2
	expr=$3
	n=$((n + 1))
	dir=$WORK/$id
	mkdir -p "$dir/userland/desktop/settings" "$dir/tests" "$dir/include/keiland" "$dir/include/truetype" "$dir/build/tmp"
	for h in "$ROOT/include/libc/keiland/"keiland*.h; do
		ln -sfn "$h" "$dir/include/keiland/$(basename "$h")"
	done
	ln -sfn "$ROOT/include/libc/truetype/truetype.h" "$dir/include/truetype/truetype.h"
	cp "$ROOT/userland/desktop/settings/"*.h "$dir/userland/desktop/settings/"
	cp "$ROOT/$ZONE" "$dir/$ZONE"
	cp "$ROOT/$PAGE" "$dir/$PAGE"
	cp "$ROOT/tests/settings-timezone-host-test.c" "$dir/tests/"
	perl -0pi -e "$expr" "$dir/$target"
	if cmp -s "$ROOT/$target" "$dir/$target"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! (cd "$dir" && cc -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Wno-format-truncation \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -I"$dir/include" -I"$dir/userland/desktop/settings" -I"$ROOT" \
	    "$ZONE" "$PAGE" tests/settings-timezone-host-test.c -o test) >"$dir/build.log" 2>&1; then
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

# M1: a dot is allowed and a parent step is not looked for.
mutate M1 "$ZONE" 's/if \(strstr\(name, "\.\."\) != NULL\)\n\t\treturn 0;//; s/c == \x27\/\x27 \|\| c == \x27_\x27/c == \x27.\x27 || c == \x27_\x27/'
# M2: an empty component is allowed.
mutate M2 "$ZONE" 's/if \(strstr\(name, "\/\/"\) != NULL\)\n\t\treturn 0;//'
# M3: the longest name is one byte too long.
mutate M3 "$ZONE" 's/length > SE_TIMEZONE_NAME_MAX\)/length > SE_TIMEZONE_NAME_MAX + 1U)/'
# M4: an absolute path is allowed.
mutate M4 "$ZONE" 's/name\[0\] == \x27\/\x27 \|\| //'
# M5: a space is allowed.
mutate M5 "$ZONE" 's/c == \x27\/\x27 \|\| c == \x27_\x27/c == \x27 \x27 || c == \x27_\x27/'
# M6: se_timezone_copy ignores user pick and overwrites chosen.
mutate M6 "$PAGE" 's/if \(!zone->picked\)\n\t\ttimezone_choose\(app\);/timezone_choose(app);/'
# M7: se_timezone_press does not set picked.
mutate M7 "$PAGE" 's/zone->picked = 1;\n\t\t//'
# M8: se_timezone_copy keeps an invalid name.
mutate M8 "$PAGE" 's/if \(!valid\)\n\t\t\tname\[0\] = \x27\\0\x27;//'
# M9: Japanese suggests Seoul.
mutate M9 "$ZONE" 's/"Asia\/Tokyo",\n\t"Europe\/Paris"/"Asia\/Seoul",\n\t"Europe\/Paris"/'
# M10: a west offset loses its sign.
mutate M10 "$ZONE" 's/sign = \x27-\x27;/sign = \x27+\x27;/'
# M11: Tokyo is at UTC+8.
mutate M11 "$ZONE" 's/"Tokyo", 540/"Tokyo", 480/'
# M12: Cairo is listed in Europe.
mutate M12 "$ZONE" 's/SE_TIMEZONE_AFRICA, "Cairo"/SE_TIMEZONE_EUROPE, "Cairo"/'
# M13: se_timezone_copy ignores error from kl_system_machine_time_zone.
mutate M13 "$PAGE" 's/if \(error != 0\)\n\t\treturn;//'
# M14: the minutes are cut at 30 instead of 60.
mutate M14 "$ZONE" 's/magnitude % 60/magnitude % 30/'
# M15: Seoul is offered under Tokyo's name.
mutate M15 "$ZONE" 's/"Asia\/Seoul", SE_TIMEZONE_ASIA/"Asia\/Tokyo", SE_TIMEZONE_ASIA/'
# M16: a language number outside the six is not refused.
mutate M16 "$ZONE" 's/if \(\(size_t\)language >= sizeof\(timezone_guesses\) \/ sizeof\(timezone_guesses\[0\]\)\)\n\t\treturn "UTC";//'
# M17: a name the table does not hold is found.
mutate M17 "$ZONE" 's/(se_timezone_find\(\n\tconst char \*name\)\n\{\n\tint i;\n\tint same;\n)/${1}\n\tif (name[0] == \x27A\x27)\n\t\treturn 0;\n/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
