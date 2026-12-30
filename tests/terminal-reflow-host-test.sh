#!/bin/sh
# Builds and runs tests/terminal-reflow-host-test.c (terminal's rows that go
# on in the next one, and how a change of the window's width lays the long
# lines out again) under AddressSanitizer and UndefinedBehaviorSanitizer,
# with gcc and with clang, then once more without them with -O2 to time a
# resize with a full scrollback.  Run from the top of the tree.
#
#   sh tests/terminal-reflow-host-test.sh [WORKDIR]
#
# WORKDIR defaults to build/tmp/terminal-reflow and is reused.  The last line
# is `terminal-reflow: PASS` or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
work=${1:-build/tmp/terminal-reflow}
mkdir -p "$work"

d=userland/desktop
sources="tests/terminal-reflow-host-test.c $d/terminal/screen.c $d/terminal/width.c $d/terminal/marks.c"
includes="-I$d/terminal -I. -Iapps/keiland/include -I$d/libtruetype"
status=0
for compiler in gcc clang
do
	"$compiler" -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
		-fsanitize=address,undefined -fno-sanitize-recover=all \
		$includes $sources -o "$work/test-$compiler" || { echo "build ($compiler): FAIL"; status=1; continue; }
	timeout 600 "$work/test-$compiler" || status=1
done

# The timing is taken without the sanitizers.
if ${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O2 -Wall -Wextra -Werror $includes $sources -o "$work/test-time"
then
	timeout 300 "$work/test-time" time || status=1
else
	echo "build (timing): FAIL"
	status=1
fi

if [ "$status" -ne 0 ]; then
	echo "terminal-reflow: FAIL"
	exit 1
fi
echo "terminal-reflow: PASS"
