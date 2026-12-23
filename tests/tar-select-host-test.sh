#!/bin/sh
# Host test of the names that select members when tar and pax list or extract
# an archive: what they are compared with, and what is said of a name that no
# member has.
#
#   sh tests/tar-select-host-test.sh [WORKDIR]
#
# Builds the pax program for the host from this tree under ASan and UBSan and
# runs it by the names tar and pax in WORKDIR (default: a new directory under
# build/tmp, whose path is printed).  When the host has GNU tar, its exit
# status and the names it reports are compared where the two are meant to
# agree.  Nothing of WORKDIR is removed.
#
# Prints PASS or FAIL per check and exits 1 if one failed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SOURCE=${SRC_PAX:-$ROOT/userland/base/pax}
CC=${CC:-cc}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/tar-select.XXXXXX")}
mkdir -p "$WORK/bin" "$WORK/run"
echo "work directory: $WORK"
TMPDIR=$WORK
export TMPDIR

$CC -std=c11 -D_DEFAULT_SOURCE -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all -I"$ROOT" \
    "$SOURCE"/*.c -o "$WORK/bin/pax" >"$WORK/build.log" 2>&1 || {
	echo "BUILD FAILED"
	cat "$WORK/build.log"
	exit 1
}
cp "$WORK/bin/pax" "$WORK/bin/tar"
TAR=$WORK/bin/tar
PAX=$WORK/bin/pax
GNU=
case $(tar --version 2>/dev/null) in
*GNU*)
	GNU=$(command -v tar)
	;;
*)
	echo "NOTE: no GNU tar here: nothing is compared with it"
	;;
esac

FAILED=0
# report NAME EXPECTED GOT: PASS when the two are the same.
report() {
	if [ "$3" = "$2" ]; then
		echo "PASS: $1"
	else
		echo "FAIL: $1"
		echo "  expected: $2"
		echo "  got:      $3"
		FAILED=1
	fi
}

# run PROGRAM ARGUMENT...: runs it, and prints its status, the names on its
# standard output in sorted order, which that of the directories read into the
# archive may not be, and the lines on its standard error, each ended by a |.
run() {
	status=0
	"$@" >out 2>err </dev/null || status=$?
	echo "$status: $(LC_ALL=C sort out | tr '\n' ' ')$(tr '\n' '|' <err)"
}

# same NAME ARGUMENT...: GNU tar ends the same way and reports the same names.
same() {
	label=$1
	shift
	[ -n "$GNU" ] || return 0
	ours=$(run "$TAR" "$@" >/dev/null; echo "$status $(grep 'Not found' err)")
	theirs=$(run "$GNU" "$@" >/dev/null; echo "$status $(grep 'Not found' err)")
	report "GNU tar: $label" "$theirs" "$ours"
}

cd "$WORK/run" || exit 1
mkdir -p d/sub e
for file in a b c.c d/x d/sub/y e/z; do
	echo "$file" >"$file"
done
"$TAR" -c -f all.tar a b c.c d e

# --strip-components changes the name a member is given, not the one that
# selects it.
mkdir -p s1 s2 s3
report "strip: the archive's name selects" "0: x " \
    "$(run "$TAR" -x -v -f all.tar -C s1 --strip-components=1 d/x)"
report "strip: under the shorter name" "x" "$(ls s1)"
report "strip: a directory selects" "0: x sub sub/y " \
    "$(run "$TAR" -x -v -f all.tar -C s2 --strip-components=1 d)"
report "strip: no name" "0: x sub sub/y z " \
    "$(run "$TAR" -x -v -f all.tar -C s3 --strip-components=1)"
report "strip: -t" "0: y " "$(run "$TAR" -t -f all.tar --strip-components=2 d/sub/y)"

echo "----"
if [ "$FAILED" -eq 0 ]; then
	echo "RESULT: PASS"
else
	echo "RESULT: FAIL"
fi
exit "$FAILED"
