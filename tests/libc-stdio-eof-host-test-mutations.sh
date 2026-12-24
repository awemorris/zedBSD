#!/bin/sh
# Mutation check of tests/libc-stdio-eof-host-test.sh.
#
#   sh tests/libc-stdio-eof-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/libc/posix.c or
# src/libc/stdio.c; the test must FAIL for it.  Prints `Mn: KILLED` or
# `Mn: SURVIVED`/`NOT APPLIED`/`CANNOT BUILD` and a last line with the outcome;
# exits 1 unless every mutation was killed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libc-stdio-eof-mut}
mkdir -p "$WORK" || exit 2
WORK=$(cd "$WORK" && pwd) || exit 2
survived=0

# mutate ID FILE PERL-EXPRESSION: applies the expression to a copy of the file and runs the test.
mutate() {
	id=$1
	file=$2
	mkdir -p "$WORK/$id"
	cp "$ROOT/src/libc/posix.c" "$ROOT/src/libc/stdio.c" "$WORK/$id/"
	perl -0pe "$3" "$ROOT/src/libc/$file" >"$WORK/$id/$file"
	if cmp -s "$ROOT/src/libc/$file" "$WORK/$id/$file"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	POSIX_C="$WORK/$id/posix.c" STDIO_C="$WORK/$id/stdio.c" WORK="$WORK/$id/work" \
		sh "$ROOT/tests/libc-stdio-eof-host-test.sh" >"$WORK/$id.log" 2>&1
	case $? in
	0)
		echo "$id: SURVIVED"
		survived=$((survived + 1))
		;;
	1)
		echo "$id: KILLED ($(grep -c '^FAIL' "$WORK/$id.log") checks failed)"
		;;
	*)
		echo "$id: CANNOT BUILD"
		survived=$((survived + 1))
		;;
	esac
}

# M1: fread does not look at the end-of-file indicator.
mutate M1 posix.c 's/if \(stream->eof\)\n\t\tgoto read_done;/if (0)\n\t\tgoto read_done;/'
# M2: the error indicator stops a read as well.
mutate M2 posix.c 's/if \(stream->eof\)\n/if (stream->eof || stream->error)\n/'
# M3: only a stream with a buffer obeys the indicator.
mutate M3 posix.c 's/if \(stream->eof\)\n/if (stream->eof && stream->buffering_mode != _IONBF)\n/'
# M4: only a stream without a buffer obeys the indicator.
mutate M4 posix.c 's/if \(stream->eof\)\n/if (stream->eof && stream->buffering_mode == _IONBF)\n/'
# M5: ungetc does not clear the indicator.
mutate M5 posix.c 's/(ungot_character = \(unsigned char\)character;\n)\t\tstream->eof = 0;\n/$1/'
# M6: a seek does not clear the indicator.
mutate M6 posix.c 's/(stream->position = \(uint64_t\)at;\n)\t\tstream->eof = 0;\n/$1/'
# M7: a seek that fails clears the indicator.
mutate M7 posix.c 's/(\t\/\* Handles the at condition\. \*\/\n)/\tstream->eof = 0;\n$1/'
# M8: a flush clears the indicator.
mutate M8 posix.c 's/(\tsize_t written;\n\toff_t unread;\n\toff_t result;\n)/$1\n\tstream->eof = 0;\n/'
# M9: clearerr does not clear the indicator.
mutate M9 stdio.c 's/(stream->error = 0;\n)\t\tstream->eof = 0;\n/$1/'
# M10: the end does not set the indicator.
mutate M10 posix.c 's/stream->eof = 1;/;/'

if [ "$survived" -eq 0 ]; then
	echo "mutations: all killed"
	exit 0
fi
echo "mutations: $survived not killed"
exit 1
