#!/bin/sh
# Mutation check of tests/system-key-flow-host-test.c.
#
#   sh tests/system-key-flow-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of the compositor's system.c; the
# test must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and exits 1 if
# any mutation survived, did not apply or did not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/system-key-flow-mut}
survived=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of system.c
# and runs the test on it.
mutate() {
	id=$1
	expr=$2
	dir=$WORK/$id
	mkdir -p "$dir/userland/desktop/wayland"
	copy=$dir/userland/desktop/wayland/system.c
	cp "$ROOT/userland/desktop/wayland/system.c" "$copy"
	perl -0pi -e "$expr" "$copy"
	if cmp -s "$ROOT/userland/desktop/wayland/system.c" "$copy"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if (cd "$ROOT" && SYSTEM_INCLUDE="$dir" \
	    sh tests/system-key-flow-host-test.sh "$dir/out") >"$dir/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	elif grep -q 'FAIL (build)' "$dir/run.log"; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
	else
		echo "$id: KILLED"
	fi
}

# M1: a join that cannot be sent does not put the store back.
mutate M1 's/if \(!wait->after && wait->staged\) \{/if (0) {/'
# M2: a failure of the daemon told after the stage does not put the store back.
mutate M2 's/if \(wait->stage == SYSTEM_NETWORK_PROFILES && wait->staged\) \{/if (0) {/'
# M3: a rollback without memory for its job is not done.
mutate M3 's/if \(wait->op == SYSTEM_KEY_ROLLBACK\) \{\n\t\t\tmemset\(&here/if (0) {\n\t\t\tmemset(&here/'
# M4: a refused join is committed.
mutate M4 's/wait->op = SYSTEM_KEY_ROLLBACK;\n\tif \(error == 0\)/wait->op = SYSTEM_KEY_COMMIT;\n\tif (error == 0)/'
# M5: the store failure is an errno value.
mutate M5 's/#define SYSTEM_STORE_FAILED\tKWL_NETWORK_STORE_FAILED/#define SYSTEM_STORE_FAILED\tEROFS/'
# M6: a key refused for its form is told as not saved.
mutate M6 's/if \(error == EINVAL\)\n\t\treturn EINVAL;\n\n\t\/\* Anything else/if (0)\n\t\treturn EINVAL;\n\n\t\/* Anything else/'
# M7: the settle of a step's failure repeats the daemon's telling without end (after is not set).
mutate M7 's/wait->after = 1U;\n\twait->request = KL_BACKEND_NETWORK_REQUEST_NONE;\n\twait->stage = SYSTEM_NETWORK_QUEUED;/wait->after = 0U;\n\twait->request = KL_BACKEND_NETWORK_REQUEST_NONE;\n\twait->stage = SYSTEM_NETWORK_QUEUED;/'

# M8: a saved network's join the network refused for its key keeps the saved key.
mutate M8 's/request == KL_BACKEND_NETWORK_REQUEST_JOIN && error == EACCES\) \{\n\t\tsystem_network_settle/request == KL_BACKEND_NETWORK_REQUEST_JOIN && error == EACCES + 1000) {\n\t\tsystem_network_settle/'
# M9: the system bar's own join of a saved network the network refused keeps the saved key.
mutate M9 's/error == EACCES && bar_ssid != NULL/error == EACCES \&\& bar_ssid == NULL/'
# M10: a failure of the device removes the saved key as well.
mutate M10 's/request == KL_BACKEND_NETWORK_REQUEST_JOIN && error == EACCES\) \{\n\t\tsystem_network_settle/request == KL_BACKEND_NETWORK_REQUEST_JOIN \&\& error != 0) {\n\t\tsystem_network_settle/'

echo "survived: $survived"
[ "$survived" -eq 0 ]
