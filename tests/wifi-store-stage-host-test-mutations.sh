#!/bin/sh
# Mutation check of tests/wifi-store-stage-host-test.c.
#
#   sh tests/wifi-store-stage-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of wifi-store.c; the test must
# FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and exits 1 if any
# mutation survived, did not apply or did not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/wifi-store-stage-mut}
survived=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of wifi-store.c
# and runs the test on it.
mutate() {
	id=$1
	expr=$2
	dir=$WORK/$id
	mkdir -p "$dir"
	cp "$ROOT/userland/base/net/wifi-store.c" "$dir/wifi-store.c"
	perl -0pi -e "$expr" "$dir/wifi-store.c"
	if cmp -s "$ROOT/userland/base/net/wifi-store.c" "$dir/wifi-store.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if (cd "$ROOT" && STORE_C="$dir/wifi-store.c" \
	    sh tests/wifi-store-stage-host-test.sh "$dir/out") >"$dir/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	elif grep -q 'FAIL (build)' "$dir/run.log"; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
	else
		echo "$id: KILLED"
	fi
}

# M1: a rollback of a replaced profile does not restore anything.
mutate M1 's/(\/\* A saved network gets its key and its mode back\. \*\/\n)/$1\treturn 0;\n/'
# M2: a rollback of a new profile leaves it in the store.
mutate M2 's/return wifi_store_forget_at\(directory, target, uid, gid, ssid,\n\t\t    error, error_capacity\);\n\n\t\/\* A saved network gets/return 0;\n\n\t\/* A saved network gets/'
# M3: a rollback restores the old key but the staged mode.
mutate M3 's/edit\.automatic = undo->automatic;/edit.automatic = 0;/'
# M4: a commit does not turn the automatic join on.
mutate M4 's/(edit\.kind = WIFI_STORE_EDIT_MODIFY;[^\n]*\n[^\n]*\n[^\n]*\n\s*)edit\.automatic = 1;/$1edit.automatic = 0;/'

echo "survived: $survived"
[ "$survived" -eq 0 ]
