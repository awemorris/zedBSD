#!/bin/sh
# Mutation check of tests/fseek-pipe-host-test.c (BUG-778).
#
#   sh tests/fseek-pipe-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/libc/posix.c; the test must
# FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a last line with the
# count; exits 1 if any mutation survived or did not apply.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/fseek-pipe-mut}
mkdir -p "$WORK"
survived=0
n=0

# mutate ID PERL-EXPRESSION: applies the expression with perl -0pe and runs the test.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	perl -0pe "$expr" "$ROOT/src/libc/posix.c" > "$WORK/$id.c"
	if cmp -s "$ROOT/src/libc/posix.c" "$WORK/$id.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if sh "$ROOT/tests/fseek-pipe-host-test.sh" "$WORK/$id.c" "$WORK/$id" >"$WORK/$id.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL' "$WORK/$id.log") checks failed)"
	fi
}

# M1: fseek sets the error indicator again when the seek fails.
mutate M1 's/(\t\tstream->last_operation = 0;\n)\t\}\n(\tstream_leave\(stream, old\);\n\n\t\/\* Returns the computed result\. \*\/\n\treturn at < 0)/$1\t} else {\n\t\tstream->error = 1;\n\t}\n$2/'
# M2: stream_write_direct stops setting the error indicator.
mutate M2 's/(\t\tif \(result < 0 && errno == EINTR\)\n\t\t\tcontinue;\n)\t\tstream->error = 1;\n/$1/'
# M3: a successful fseek stops recording the position.
mutate M3 's/\t\tstream->position = \(uint64_t\)at;\n//'
# M4: the flush of an unreadable seek-back is an error for every errno.
mutate M4 's/if \(errno != ESPIPE\)/if (1)/'
# M5: the flush never reports a failed seek-back.
mutate M5 's/if \(errno != ESPIPE\)/if (0)/'
# M6: the flush drops the unread bytes when it cannot seek back (BUG-796).
mutate M6 's/(\t\t\t\}\n\n)(\t\t\t\/\* Reports successful completion\. \*\/\n\t\t\treturn 0;\n\t\t\}\n\t\tstream->buffer_start)/$1\t\t\tstream->buffer_start = stream->buffer_length = 0;\n$2/'
# M7: fseek ignores a failed write of the buffer before the seek.
mutate M7 's/(stream->last_operation == 2 && stream_flush_locked\(stream\) == )EOF\) \{\n\t\tstream_leave\(stream, old\);/${1}12345) {\n\t\tstream_leave(stream, old);/'
# M8: fseek forgets to drop the pushed-back character when it succeeds.
mutate M8 's/(\t\tstream->eof = 0;\n)\t\tstream->ungot_character = EOF;\n(\t\tstream->buffer_start = stream->buffer_length = 0;\n\t\tstream->last_operation = 0;)/$1$2/'

# M9: fwrite leaves the bytes of a read in the buffer when the flush kept them.
mutate M9 's/\n\t\t\/\* The flush keeps the unread bytes[^\n]*\n\t\tstream->buffer_start = stream->buffer_length = 0;//'
# M10: the flush of a pipe reader sets the error indicator.
mutate M10 's/(\t\t\t\}\n\n)(\t\t\t\/\* Reports successful completion\. \*\/\n\t\t\treturn 0;\n\t\t\}\n\t\tstream->buffer_start)/$1\t\t\tstream->error = 1;\n$2/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
