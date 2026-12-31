#!/bin/sh
# Builds and runs, from the top of the tree, the host test of the end of a
# session that a sessiond before left running:
# tests/sessiond-session-left-host-test.c with sessiond's real session.c and
# sweep-rules.c.
#
#   sh tests/sessiond-session-left-host-test.sh [BUILD_DIR]
#
# It is never run as root.  Before anything runs, the preprocessed text of the
# included source is checked to hold no call of the system's kill or fork.
# LEFT_SESSIOND_DIR names another copy of userland/desktop/sessiond.
# Last line: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
top=$(pwd)
out=${1:-build/tmp/sessiond-session-left}
sessiond=${LEFT_SESSIOND_DIR:-userland/desktop/sessiond}

user=$(id -u)
if [ "$user" = 0 ] || [ -z "$user" ]; then
	echo "FAIL (not to be run as root)"
	exit 1
fi

mkdir -p "$out/include" || exit 1
out=$(cd "$out" && pwd) || exit 1
[ -e "$out/include/uapi" ] || ln -s "$top/include/uapi" "$out/include/uapi" || exit 1
TMPDIR=$out
export TMPDIR

# Sections and their collection leave out what of session.c the test does not reach.
flags="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -ffunction-sections -fdata-sections -I. -I$out/include -I$sessiond -Iuserland/desktop/sessiond"
CC=${CC:-cc}
source="-DLEFT_SESSION_C=\"$sessiond/session.c\""

# The included source calls the test's kill and fork, not the system's.
$CC $flags $source -E tests/sessiond-session-left-host-test.c > "$out/preprocessed.i" || { echo "FAIL (preprocess)"; exit 1; }
awk '/^int test_replaced_begin;/ { inside = 1; next } /^int test_replaced_end;/ { inside = 0 } inside' "$out/preprocessed.i" |
	sed 's/"\([^"\\]\|\\.\)*"//g' > "$out/replaced.i"
if grep -nwE 'kill|fork|killpg|vfork' "$out/replaced.i"; then
	echo "FAIL (the system's kill or fork is called from the included source)"
	exit 1
fi
kills=$(grep -cw test_kill "$out/replaced.i")
forks=$(grep -cw test_fork "$out/replaced.i")
if [ "$kills" -lt 5 ] || [ "$forks" -lt 3 ]; then
	echo "FAIL (the replaced text holds test_kill $kills and test_fork $forks times)"
	exit 1
fi

$CC $flags -c "$sessiond/sweep-rules.c" -o "$out/sweep-rules.o" || { echo "FAIL (build sweep-rules)"; exit 1; }
if nm -u "$out/sweep-rules.o" | grep -wE 'kill|fork|killpg|vfork'; then
	echo "FAIL (the rules call the system's kill or fork)"
	exit 1
fi
$CC $flags -Wl,--gc-sections $source tests/sessiond-session-left-host-test.c "$out/sweep-rules.o" -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }

# A directory new in every run.
run_dir=$(mktemp -d "$out/run.XXXXXX") || { echo "FAIL (no directory)"; exit 1; }
if ! timeout 60 "$out/test" "$run_dir"; then
	echo "FAIL"
	exit 1
fi

echo "PASS"
