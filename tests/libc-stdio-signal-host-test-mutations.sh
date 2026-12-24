#!/bin/sh
# Mutation check of tests/libc-stdio-signal-host-test.sh.
#
#   sh tests/libc-stdio-signal-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of one of the files of src/libc;
# the test must FAIL for it.  Prints `Mn: KILLED` or
# `Mn: SURVIVED`/`NOT APPLIED`/`CANNOT BUILD` and a last line with the outcome;
# exits 1 unless every mutation was killed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libc-stdio-signal-mut}
mkdir -p "$WORK" || exit 2
WORK=$(cd "$WORK" && pwd) || exit 2
survived=0

# mutate ID VARIABLE FILE PERL-EXPRESSION: applies the expression to a copy of
# the file and runs the test with the variable naming the copy.
mutate() {
	id=$1
	variable=$2
	file=$3
	mkdir -p "$WORK/$id"
	perl -0pe "$4" "$ROOT/src/libc/$file" >"$WORK/$id/$file"
	if cmp -s "$ROOT/src/libc/$file" "$WORK/$id/$file"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	env "$variable=$WORK/$id/$file" VARIANTS=gcc WORK="$WORK/$id/work" \
		sh "$ROOT/tests/libc-stdio-signal-host-test.sh" >"$WORK/$id.log" 2>&1
	case $? in
	0)
		echo "$id: SURVIVED"
		survived=$((survived + 1))
		;;
	1)
		echo "$id: KILLED ($(grep -c '^FAIL ' "$WORK/$id.log") checks failed)"
		;;
	*)
		echo "$id: CANNOT BUILD"
		survived=$((survived + 1))
		;;
	esac
}

# M1: fread retries a read that a signal cut.
mutate M1 POSIX_C posix.c 's/(\t\tstream->error = 1;\n\t\tbreak;\n\t\}\nread_done:)/\t\tif (errno == EINTR)\n\t\t\tcontinue;\n$1/'
# M2: getdelim gives the line that was cut.
mutate M2 OPENBSD_C openbsd.c 's/if \(byte == EOF\) \{\n\t\tended/if (0) {\n\t\tended/'
# M3: fgets gives the line that was cut.
mutate M3 POSIX_C posix.c 's/if \(c == EOF\) \{\n\t\tended/if (0) {\n\t\tended/'
# M4: fgetln gives the line that was cut.
mutate M4 STDIO_EXTRA_C stdio-extra.c 's/if \(character == EOF\) \{\n\t\tended/if (0) {\n\t\tended/'
# M5: fgetws gives the line that was cut.
mutate M5 WIDE_EXTRA_C wide-extra.c 's/if \(c == WEOF\) \{\n\t\tended/if (0) {\n\t\tended/'
# M6 to M9: the error indicator, which an earlier read may have left, is taken
# for the failure of this one.
mutate M6 OPENBSD_C openbsd.c 's/ended = feof\(stream\);/ended = !ferror(stream);/'
mutate M7 POSIX_C posix.c 's/(if \(c == EOF\) \{\n\t\t)ended = feof\(stream\);/$1ended = !ferror(stream);/'
mutate M8 STDIO_EXTRA_C stdio-extra.c 's/ended = feof\(stream\);/ended = !ferror(stream);/'
mutate M9 WIDE_EXTRA_C wide-extra.c 's/ended = feof\(stream\);/ended = !ferror(stream);/'
# M10: fgetwc calls a read that failed a bad sequence.
mutate M10 WIDE_C wide.c 's/if \(initial == 0 && ended != 0\)/if (initial == 0)/'
# M11: a formatted read calls a read that failed a bad sequence.
mutate M11 SCAN_C scan.c 's/if \(ended != 0\)\n\t\t\t\terrno = EILSEQ;/errno = EILSEQ;/'

if [ "$survived" -eq 0 ]; then
	echo "mutations: all killed"
	exit 0
fi
echo "mutations: $survived not killed"
exit 1
