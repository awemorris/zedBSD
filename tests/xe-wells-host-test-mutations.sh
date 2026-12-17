#!/bin/sh
# Mutation check of tests/xe-wells-host-test.sh.
#
#   sh tests/xe-wells-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of native.c or power-well.c; the
# test must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a last
# line with the count; exits 1 if any mutation survived, did not apply or did
# not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/xe-wells-mut}
xe=src/drivers/gpu/xe
bad=0
n=0

# mutate ID native|well PERL-EXPRESSION
mutate() {
	id=$1
	which=$2
	expr=$3
	n=$((n + 1))
	dir=$WORK/$id
	mkdir -p "$dir"
	if [ "$which" = native ]; then
		src=$ROOT/$xe/display/native.c
		dst=$dir/native.c
	else
		src=$ROOT/$xe/display/power-well.c
		dst=$dir/power-well.c
	fi
	cp "$src" "$dst"
	perl -0pi -e "$expr" "$dst"
	if cmp -s "$src" "$dst"; then
		echo "$id: NOT APPLIED"
		bad=$((bad + 1))
		return
	fi
	if [ "$which" = native ]; then
		(cd "$ROOT" && NATIVE_C=$dst sh tests/xe-wells-host-test.sh "$dir/out") >"$dir/run.log" 2>&1
	else
		(cd "$ROOT" && POWER_WELL_C=$dst sh tests/xe-wells-host-test.sh "$dir/out") >"$dir/run.log" 2>&1
	fi
	if grep -q 'FAIL (build)' "$dir/run.log"; then
		echo "$id: DID NOT BUILD"
		bad=$((bad + 1))
	elif [ "$(tail -n 1 "$dir/run.log")" = PASS ]; then
		echo "$id: SURVIVED"
		bad=$((bad + 1))
	else
		echo "$id: KILLED ($(tail -n 1 "$dir/run.log"))"
	fi
}

# M1: the fix is taken back: no power well 1 after the takeover in native.c.
mutate M1 native 's/\terror = drv_xe_de_well_on\(&native->de, XE_DE_WELL_1\);\n\tif \(error != 0\) \{\n\t\tdrv_xe_de_dc_off_put\(&native->de, XE_DC_START\);\n\t\treturn EIO;\n\t\}\n//'
# M2: power well 1 is taken after the DMC is read instead of right after the takeover.
mutate M2 native 's/(\terror = drv_xe_de_well_on\(&native->de, XE_DE_WELL_1\);)/\t\/\* moved \*\/\n\tdrv_xe_dmc_init(&native->dmc);\n$1/'
# M3: a well turned on is not recorded as the driver's.
mutate M3 well 's/\tpower->wells_taken \|= 1U << well;\n\treturn 0;/\treturn 0;/'
# M4: the second half of the power down does not turn power well 1 off.
mutate M4 well 's/\t\t\(void\)drv_xe_de_well_off\(de, XE_DE_WELL_1\);\n\t\treturn 0;/\t\treturn 0;/'

echo "$n mutations, $bad not killed"
[ "$bad" -eq 0 ]
