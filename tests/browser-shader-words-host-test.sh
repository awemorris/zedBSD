#!/bin/sh
# Counts the words of every shader of the browser's generated headers: none may
# take or give more than 32, the most the Raspberry Pi's GPU passes, and
# shaders.h holds the shaders of paint/shaders/.  No shader compiler is needed.
#
#   sh tests/browser-shader-words-host-test.sh [WORKDIR]
#
# WORKDIR is where the copy with a module of 33 words goes, which the check
# must refuse (default build/tmp/browser-shader-words).  The last line is
# `browser-shader-words-host-test: PASS` or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/browser-shader-words}
PAINT=$ROOT/userland/desktop/libbrowser/paint
REGENERATE=$PAINT/shaders/regenerate.py

# The generated headers to count, one path each (a header of other shaders is added here).
HEADERS="$PAINT/shaders.h $PAINT/video-shaders.h"
status=0
mkdir -p "$WORK"

# Every header is counted.
for header in $HEADERS; do
	timeout 300 /usr/bin/python3 -I "$REGENERATE" --check="$header" || status=1
done

# A copy of shaders.h with a module that takes 33 words in (nine vec4 but one component) must be refused.
timeout 300 /usr/bin/python3 -I - "$PAINT/shaders.h" "$WORK/over.h" <<'PY'
import sys
# A module of nothing but the types and the inputs of 8 vec4 at locations 0 to 7 and a float at 8: 33 words.
words = [0x07230203, 0x00010000, 0, 64, 0]
def instruction(code, *operands):
    words.extend([((len(operands) + 1) << 16) | code] + list(operands))
for location in range(9):
    instruction(71, 10 + location, 30, location)
instruction(22, 1, 32)
instruction(23, 2, 1, 4)
instruction(32, 3, 1, 2)
instruction(32, 4, 1, 1)
for location in range(8):
    instruction(59, 3, 10 + location, 1)
instruction(59, 4, 18, 1)
text = open(sys.argv[1]).read()
module = "static const uint32_t paint_over_frag[] = {%s};\n" % ", ".join("0x%08xU" % word for word in words)
open(sys.argv[2], "w").write(text + module)
PY
if timeout 300 /usr/bin/python3 -I "$REGENERATE" --check="$WORK/over.h" > "$WORK/over.log"; then
	echo "a module of 33 words was not refused"
	status=1
elif ! grep -q '^paint_over_frag .* in 33 .*OVER' "$WORK/over.log"; then
	cat "$WORK/over.log"
	echo "the copy was refused for another reason"
	status=1
else
	echo "a module of 33 words is refused"
fi

# The test's own verdict.
if [ $status -eq 0 ]; then
	echo "browser-shader-words-host-test: PASS"
else
	echo "browser-shader-words-host-test: FAIL"
fi
exit $status
