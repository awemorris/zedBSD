#!/bin/sh
# Mutation check of tests/devfs-block-ioctl-host-test.c.
#
#   sh tests/devfs-block-ioctl-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/dev/devfs.c; the test, built
# against the copy, must FAIL.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a last
# line with the count; exits 1 if any mutation survived or did not apply.  The
# unmutated source must PASS first.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
SRC=src/kern/dev/devfs.c
WORK=${1:-${TMPDIR:-build/tmp}/devfs-block-ioctl-mut}
mkdir -p "$WORK"
survived=0
n=0

# mutate ID OLD NEW: replaces the first OLD (an exact string) with NEW in a copy and runs the test.
mutate() {
	id=$1
	n=$((n + 1))
	if ! OLD=$2 NEW=$3 SRC=$SRC OUT=$WORK/$id.c /usr/bin/python3 -I -c '
import os
s = open(os.environ["SRC"]).read()
if os.environ["OLD"] not in s:
    raise SystemExit(1)
open(os.environ["OUT"], "w").write(s.replace(os.environ["OLD"], os.environ["NEW"], 1))
'; then
		echo "$id: DID NOT APPLY"
		survived=$((survived + 1))
		return
	fi
	if sh tests/devfs-block-ioctl-host-test.sh "$WORK/$id" "$WORK/$id.c" >"$WORK/$id.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED"
	fi
}

sh tests/devfs-block-ioctl-host-test.sh "$WORK/base" "$SRC" >"$WORK/base.log" 2>&1 ||
	{ echo "unmutated source fails"; cat "$WORK/base.log"; exit 1; }

FWD='	error = disk_ioctl(file->f_data, request, (void *)argument);
	if (error != 0)
		return error;
	return 0;
'
# M1: the old unfiltered forward comes back (every request reaches the disk).
mutate M1 '	return ENOTTY;
}' "$FWD"'	return ENOTTY;
}'
# M2: a forward of request 1 only (request 1 added to an allowed table).
mutate M2 '	return ENOTTY;
}' '	if (request == 1UL) {
'"$FWD"'	}
	return ENOTTY;
}'
# M3: the refusal answers success instead of an error.
mutate M3 '	return ENOTTY;
}' '	return 0;
}'
# M4: the refusal answers another errno.
mutate M4 '	return ENOTTY;
}' '	return EINVAL;
}'
# M5: the identity query is dropped.
mutate M5 'error = block_identity_get(file->f_data, &identity);' 'error = EINVAL;'
# M6: the administrative requests need no privilege.
mutate M6 'allowed = cred_is_superuser(cred);' 'allowed = 1;'
# M7: the gone-disk check is dropped.
mutate M7 '	if (file->f_data == NULL)
		return ENXIO;

	/* Copies the identity out' '	/* Copies the identity out'

echo "mutations: $n, survived: $survived"
[ "$survived" -eq 0 ]
