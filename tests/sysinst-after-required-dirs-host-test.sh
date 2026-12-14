#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Static check that su_base_after() (userland/base/sysinst/base.c), the step
# the NEW sysinst always runs after the root file system was put in place,
# calls su_required_dirs_make(), and that the staging code (which the OLD
# sysinst runs) does not hold the only copy of it.  BUG-790: the call was in
# the staging path, so an upgrade started by an older sysinst never made
# /var/tmp.  This is a source check, so it is weaker than running the step.
#
#   sh tests/sysinst-after-required-dirs-host-test.sh [path/to/base.c]

file=${1:-userland/base/sysinst/base.c}

if [ ! -f "$file" ]; then
	echo "usage: sysinst-after-required-dirs-host-test.sh [base.c]" >&2
	exit 2
fi

# The body of su_base_after: from its definition line to the closing brace at column 0.
body=$(awk '
	/^su_base_after\(/ { inside = 1 }
	inside { print }
	inside && /^}/ { exit }
' "$file")

if [ -z "$body" ]; then
	echo "FAIL su_base_after not found in $file"
	echo "sysinst-after-required-dirs-host-test: FAIL (1)"
	exit 1
fi

failures=0

# Finds the calls and the statement of su_base_after (at one tab of indentation)
# each is inside.  A call under a condition on prune, packages, placed or failed
# (or on the call's own line) is not "always", so it does not count.
result=$(printf '%s\n' "$body" | awk '
	/^\t[^\t\n]/ && !/^\t\/\*/ { header = $0 }
	/su_required_dirs_make\(/ {
		calls++
		if (header ~ /prune|packages|placed|failed/ || $0 ~ /(prune|packages|placed|failed)/)
			conditional++
	}
	END { printf "%d %d\n", calls, conditional }
')
calls=${result% *}
conditional=${result#* }

if [ "$calls" -eq 0 ]; then
	echo "FAIL su_base_after does not call su_required_dirs_make"
	failures=$((failures + 1))
elif [ "$conditional" -ne 0 ]; then
	echo "FAIL su_required_dirs_make is called only under a condition in su_base_after"
	failures=$((failures + 1))
else
	echo "ok   su_base_after calls su_required_dirs_make whatever prune and packages are"
fi

if [ "$failures" -ne 0 ]; then
	echo "sysinst-after-required-dirs-host-test: FAIL ($failures)"
	exit 1
fi
echo "sysinst-after-required-dirs-host-test: PASS"
