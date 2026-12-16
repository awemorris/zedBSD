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

# mutate ID VARIABLE FILE PERL-EXPRESSION: applies the expression to a copy of
# FILE and runs the test on it (VARIABLE is STORE_C or REFUSAL_C).
mutate() {
	id=$1
	variable=$2
	file=$3
	expr=$4
	dir=$WORK/$id
	mkdir -p "$dir"
	copy=$dir/$(basename "$file")
	cp "$ROOT/$file" "$copy"
	perl -0pi -e "$expr" "$copy"
	if cmp -s "$ROOT/$file" "$copy"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if (cd "$ROOT" && env "$variable=$copy" \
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

STORE=userland/base/net/wifi-store.c
REFUSAL=userland/base/networkd/wifi-refusal.c

# M1: a rollback of a replaced profile does not restore anything.
mutate M1 STORE_C $STORE 's/(\/\* A saved network gets its key and its mode back\. \*\/\n)/$1\treturn 0;\n/'
# M2: a rollback of a new profile leaves it in the store.
mutate M2 STORE_C $STORE 's/if \(!undo->existed\) \{\n\t\tresult = wifi_store_forget_at/if (0) {\n\t\tresult = wifi_store_forget_at/'
# M3: a rollback restores the old key but the staged mode.
mutate M3 STORE_C $STORE 's/edit\.automatic = undo->automatic;/edit.automatic = 0;/'
# M4: a commit does not turn the automatic join on.
mutate M4 STORE_C $STORE 's/(edit\.kind = WIFI_STORE_EDIT_MODIFY;[^\n]*\n[^\n]*\n[^\n]*\n\s*)edit\.automatic = 1;/$1edit.automatic = 0;/'
# M5: a key the network refused is not removed.
mutate M5 REFUSAL_C $REFUSAL 's/\treturn 1;\n\}/\treturn error == ENOENT;\n}/'
# M6: a refusal removes the key after the link came up too.
mutate M6 REFUSAL_C $REFUSAL 's/if \(l2_succeeded\)/if (l2_succeeded < 0)/'
# M7: a failure of the device removes the key as well.
mutate M7 REFUSAL_C $REFUSAL 's/if \(error != EACCES\)\n\t\treturn 0;/if (error == 0)\n\t\treturn 0;/'

echo "survived: $survived"
[ "$survived" -eq 0 ]
