#!/bin/sh
# Static check of who may take the superuser's places of the file pool.
#
#   sh tests/file-open-callers-static-test.sh
#
# The page cache (src/kern/vm/) opens handles for whoever touches a page,
# so each file_open_resolved_class() call there must give class 0 (a user's
# open).  The path lookup (src/kern/vfs/namei.c) and the overlay
# (src/drivers/fs/overlayfs.c) open on behalf of a caller, so they must use
# file_open_resolved_caller() or file_open_resolved_class(), never the
# privileged file_open_resolved().  Prints PASS, or what is wrong and
# exits 1.  Nothing is written.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$ROOT" || exit 1
fail=0

# Every file_open_resolved_class() call under src/kern/vm/ ends in ", 0);".
calls=0
for f in $(git grep -l 'file_open_resolved_class(' -- src/kern/vm/); do
	out=$(awk -v file="$f" '
		/file_open_resolved_class\(/ { text = ""; start = NR; active = 1 }
		active {
			text = text $0
			if ($0 ~ /;[ \t]*$/) {
				active = 0
				gsub(/[ \t\n]+/, " ", text)
				n++
				if (text !~ /, 0\);[ ]*$/)
					printf "%s:%d: class is not 0: %s\n", file, start, text
			}
		}
		END { printf "COUNT %d\n", n }
	' "$f")
	echo "$out" | grep -v '^COUNT' && fail=1
	calls=$((calls + $(echo "$out" | sed -n 's/^COUNT //p')))
done
if [ "$calls" -lt 2 ]; then
	echo "expected the calls in src/kern/vm/object.c and object-sync.c, found $calls"
	fail=1
fi

# No privileged file_open_resolved( in namei.c and overlayfs.c.
if git grep -n -E '(^|[^_[:alnum:]])file_open_resolved\(' -- \
    src/kern/vfs/namei.c src/drivers/fs/overlayfs.c; then
	echo "a privileged file_open_resolved() call in namei.c or overlayfs.c"
	fail=1
fi

# The callers are there (a check of nothing would pass whatever is done).
if ! git grep -q 'file_open_resolved_caller(' -- src/drivers/fs/overlayfs.c; then
	echo "no file_open_resolved_caller() call in overlayfs.c"
	fail=1
fi

if [ "$fail" -ne 0 ]; then
	echo "file-open-callers-static-test: FAIL"
	exit 1
fi
echo "file-open-callers-static-test: PASS"
