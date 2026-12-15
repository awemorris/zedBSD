#!/bin/sh
# Mutation check of tests/usb-audio-stream-host-test.c.
#
#   sh tests/usb-audio-stream-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of
# src/drivers/usb/usb-audio-pcm.c; the test must FAIL for it.  Prints
# `Mn: KILLED` or `Mn: SURVIVED` and a last line with the count; exits 1 if
# any mutation survived or did not apply.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/usb-audio-stream-mut}
SOURCE=src/drivers/usb/usb-audio-pcm.c
mkdir -p "$WORK"
survived=0
n=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of the source
# and runs the test built with that copy.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	mkdir -p "$WORK/$id"
	target="$WORK/$id/usb-audio-pcm.c"
	cp "$ROOT/$SOURCE" "$target"
	perl -0pi -e "$expr" "$target"
	if cmp -s "$ROOT/$SOURCE" "$target"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! cc -std=c99 -O1 -Wall -Wextra -I"$ROOT/include" \
	    "$target" "$ROOT/tests/usb-audio-stream-host-test.c" \
	    -o "$WORK/$id/test" >"$WORK/$id/build.log" 2>&1; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	if timeout 120 "$WORK/$id/test" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL' "$WORK/$id/run.log") checks failed)"
	fi
}

# M1: a read restarts at offset 1 after the end of the ring.
mutate M1 's/(\t\tif \(pos == ring_bytes\)\n\t\t\t)pos = 0U;/${1}pos = 1U;/'
# M2: a write restarts at offset 1 after the end of the ring.
mutate M2 's/(kern_memcpy\(ring \+ pos, src, take\);.*?if \(pos == ring_bytes\)\n\t\t\t)pos = 0U;/${1}pos = 1U;/s'
# M3: a read drops what is left past the end of the ring (the old plan).
mutate M3 's/\t\tn -= take;/\t\tn -= (n > room) ? n : take;/'
# M4: a write drops what is left past the end of the ring.
mutate M4 's/(kern_memcpy\(ring \+ pos, src, take\);\n\t\tsrc \+= take;\n)\t\tn -= take;/${1}\t\tn -= (n > room) ? n : take;/'
# M5: a read does not reduce a position beyond the ring.
mutate M5 's/\tpos = pos % ring_bytes;\n//'
# M6: a write does not reduce a position beyond the ring.
mutate M6 's/(src == NULL.*?)\tpos = pos % ring_bytes;\n/${1}/s'
# M7: a read returns the position one byte late.
mutate M7 's/(Succeeded: the ring offset where the next read starts\. \*\/\n\treturn )pos;/${1}(pos + 1U) % ring_bytes;/'
# M8: a write returns the position one byte late.
mutate M8 's/(Succeeded: the ring offset where the next write starts\. \*\/\n\treturn )pos;/${1}(pos + 1U) % ring_bytes;/'
# M9: a packet is laid at a fixed spacing of the largest packet, not of its length.
mutate M9 's/offsets\[i\] = total;/offsets[i] = (uint32_t)i * 196U;/'
# M10: every packet takes the length of the first.
mutate M10 's/lengths\[i\] = pkt_bytes\[i\];/lengths[i] = pkt_bytes[0];/'
# M11: the total counts the first packet each time.
mutate M11 's/total \+= pkt_bytes\[i\];/total += pkt_bytes[0];/'
# M12: the total is the last packet only.
mutate M12 's/total \+= pkt_bytes\[i\];/total = pkt_bytes[i];/'
# M13: the rate generator adds the extra frame one packet late.
mutate M13 's/state->accum >= state->packets_per_sec/state->accum > state->packets_per_sec/'

echo "$n mutations, $survived survived"
[ "$survived" -eq 0 ]
