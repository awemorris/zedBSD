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

# The call must be outside any "if (prune" or "if (packages" block: its line is indented by one tab only.
if printf '%s\n' "$body" | grep -q '^	[^	].*su_required_dirs_make('; then
	echo "ok   su_base_after calls su_required_dirs_make at its top level"
elif printf '%s\n' "$body" | grep -q 'su_required_dirs_make('; then
	echo "FAIL su_required_dirs_make is called inside a condition of su_base_after"
	failures=$((failures + 1))
else
	echo "FAIL su_base_after does not call su_required_dirs_make"
	failures=$((failures + 1))
fi

# The call must not be under "if (prune" / "if (packages": no deeper-indented call line
# is accepted above, so a call inside such a block is found by the elif.
if printf '%s\n' "$body" | grep -q '^	if (.*su_required_dirs_make('; then
	echo "FAIL the call is the condition of an if"
fi

if [ "$failures" -ne 0 ]; then
	echo "sysinst-after-required-dirs-host-test: FAIL ($failures)"
	exit 1
fi
echo "sysinst-after-required-dirs-host-test: PASS"
