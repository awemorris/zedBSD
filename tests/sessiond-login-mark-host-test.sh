#!/bin/sh
# Builds and runs, from the top of the tree,
# tests/sessiond-login-mark-host-test.c (sessiond's real login-mark.c on a
# file in a directory of its own).
#
#   sh tests/sessiond-login-mark-host-test.sh [BUILD_DIR]
#
# It is never run as root: one check relies on a directory that cannot be
# written.  LOGIN_MARK_C names another copy of login-mark.c.  Last line:
# PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
out=${1:-build/tmp/sessiond-login-mark}

user=$(id -u)
if [ "$user" = 0 ] || [ -z "$user" ]; then
	echo "FAIL (not to be run as root)"
	exit 1
fi

mkdir -p "$out" || exit 1

flags="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -I. -Iuserland/desktop/sessiond"
defines=
if [ -n "${LOGIN_MARK_C:-}" ]; then
	defines="-DLOGIN_MARK_SOURCE=\"$LOGIN_MARK_C\""
fi
${CC:-cc} $flags $defines tests/sessiond-login-mark-host-test.c -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }

# The mark goes into a directory of its own, new in every run.
mark_dir=$(mktemp -d "$out/run.XXXXXX") || { echo "FAIL (no directory for the mark)"; exit 1; }
if ! timeout 30 "$out/test" "$mark_dir"; then
	echo "FAIL"
	exit 1
fi

echo "PASS"
