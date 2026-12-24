#!/bin/sh
# Host test of tar and pax run with standard input, output or error closed:
# what is archived, listed and extracted, with and without gzip.
#
#   sh tests/tar-closed-descriptors-host-test.sh [WORKDIR]
#
# Builds the pax program for the host from this tree under ASan and UBSan and
# runs it by the names tar and pax in WORKDIR (default: a new directory under
# build/tmp, whose path is printed), with the gzip of the host.  SRC_PAX names
# another directory of the source to test.  Nothing of WORKDIR is removed.
#
# Prints PASS or FAIL per check and exits 1 if one failed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SOURCE=${SRC_PAX:-$ROOT/userland/base/pax}
CC=${CC:-cc}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/tar-closed.XXXXXX")}
mkdir -p "$WORK/bin" "$WORK/run"
echo "work directory: $WORK"
TMPDIR=$WORK
export TMPDIR

$CC -std=c11 -D_DEFAULT_SOURCE -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all -I"$ROOT" \
    "$SOURCE"/*.c "$ROOT/userland/base/common/multibyte.c" -o "$WORK/bin/pax" >"$WORK/build.log" 2>&1 || {
	echo "BUILD FAILED"
	cat "$WORK/build.log"
	exit 1
}
cp "$WORK/bin/pax" "$WORK/bin/tar"
TAR=$WORK/bin/tar
PAX=$WORK/bin/pax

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

# closed WHICH COMMAND...: runs the command with the descriptors whose numbers
# are in WHICH closed, and gives its status.
closed() {
	which=$1
	shift
	(
		case $which in *0*) exec 0<&- ;; esac
		case $which in *1*) exec 1>&- ;; esac
		case $which in *2*) exec 2>&- ;; esac
		exec "$@"
	)
}

cd "$WORK/run" || exit 1
mkdir -p d
for file in a d/x; do
	echo "$file" >"$file"
done
"$TAR" -c -f good.tar a d
"$TAR" -c -z -f good.tgz a d

for which in none 0 1 2 01 02 12 012; do
	for kind in tar tgz; do
		# Written: every member, and nothing of -v or of a message in it.
		compress=
		[ "$kind" = tgz ] && compress=-z
		status=0
		closed "$which" "$TAR" -c $compress -v -f "new-$which.$kind" a nosuch d >out 2>err || status=$?
		report "-c $kind, closed: $which" "2: a d d/x " \
		    "$status: $("$TAR" -t -f "new-$which.$kind" 2>&1 | tr '\n' ' ')"

		# Extracted from the file, whatever becomes of the names of -v.
		want=0
		case $which in *1*) want=2 ;; esac
		mkdir -p "x-$which-$kind"
		status=0
		closed "$which" "$TAR" -x -v -f "good.$kind" -C "x-$which-$kind" >out 2>err || status=$?
		report "-x $kind, closed: $which" "$want: a d/x" \
		    "$status: $(cat "x-$which-$kind/a" 2>&1) $(cat "x-$which-$kind/d/x" 2>&1)"

		# Listed, which fails when the names have nowhere to go.
		names="a d d/x "
		case $which in *1*) names= ;; esac
		status=0
		closed "$which" "$TAR" -t -f "good.$kind" >out 2>err || status=$?
		report "-t $kind, closed: $which" "$want: $names" "$status: $(tr '\n' ' ' <out)"
	done

	# pax names the members on standard error.
	status=0
	closed "$which" "$PAX" -w -v -f "pax-$which.tar" a nosuch d >out 2>err || status=$?
	report "pax -w, closed: $which" "1: a d d/x " \
	    "$status: $("$PAX" -f "pax-$which.tar" 2>&1 | tr '\n' ' ')"
done

# An archive on a descriptor that is closed is an error still.
status=0
closed 0 "$TAR" -t -f - >out 2>err || status=$?
report "-t from a closed standard input" "2: 0" "$status: $(wc -c <out | tr -d ' ')"
for compress in '' -z; do
	status=0
	closed 1 "$TAR" -c $compress -f - a 2>err || status=$?
	report "-c $compress to a closed standard output" "2" "$status"
done

# An archive on standard input, compressed too, with the others closed.
for kind in tar tgz; do
	mkdir -p "p-$kind"
	status=0
	closed 12 "$TAR" -x -C "p-$kind" <"good.$kind" || status=$?
	report "-x $kind from standard input" "0: d/x" "$status: $(cat "p-$kind/d/x" 2>&1)"
	mkdir -p "q-$kind"
	status=0
	cat "good.$kind" | closed 12 "$TAR" -x -C "q-$kind" || status=$?
	report "-x $kind from a pipe" "0: d/x" "$status: $(cat "q-$kind/d/x" 2>&1)"
done

echo "----"
if [ "$FAILED" -eq 0 ]; then
	echo "RESULT: PASS"
else
	echo "RESULT: FAIL"
fi
exit "$FAILED"
