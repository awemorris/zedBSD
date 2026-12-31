#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Runs the host tools of zcc on sources that fail and on the words of a
# compiler's command line that the preprocessor takes: what is left on the
# disk, what is said, and the exit status.
#
# The tools and the sysroot come from "make toolchain-zcc" and "make sysroot".

set -u
root=$(cd "$(dirname "$0")/.." && pwd)
bin=${ZCC_BIN:-$root/build/zcc/bin}
sysroot=${ZCC_SYSROOT:-$root/build/x86_64/sysroot}
work=$root/build/tmp/zcc-failed-source
cc="$bin/cc --target x86_64 --sysroot=$sysroot"
failed=0
checks=0

if [ ! -x "$bin/cc" ]; then
	echo "zcc-failed-source: FAIL (no $bin/cc)"
	exit 1
fi
mkdir -p "$work"
cd "$work" || exit 1

# Counts one check: its name, then the words of a test(1).
check() {
	name=$1
	shift
	checks=$((checks + 1))
	if ! test "$@"; then
		echo "zcc-failed-source: $name: FAIL"
		failed=1
	fi
}

printf 'int good(void) { return 1; }\n' > good.c
printf '#error stop\nint bad;\n' > bad.c
printf 'int bad(void) { return missing; }\n' > wrong.c

# An output of an earlier run does not stay behind a source that failed.
for mode in E S c; do
	source=wrong.c
	[ $mode = E ] && source=bad.c
	$cc -$mode good.c -o out.$mode 2> /dev/null
	check "-$mode writes" -s out.$mode
	$cc -$mode $source -o out.$mode 2> /dev/null
	check "-$mode fails" $? -eq 1
	check "-$mode leaves nothing" ! -e out.$mode
done

# The name made from the source's own is treated the same way.
printf old > wrong.o
$cc -c wrong.c good.c 2> /dev/null
check "own name removed" ! -e wrong.o
check "other source compiled" -s good.o

# A source named as its own output, a device and an output of a missing source stay.
cp bad.c self.i
$cc -E -x c self.i -o self.i 2> /dev/null
check "source kept" -s self.i
$cc -E bad.c -o /dev/null 2> /dev/null
check "device kept" -c /dev/null
printf old > kept
$cc -E missing.c -o kept 2> /dev/null
check "missing source" -s kept

# A note goes with the warning that -w takes away, and stays without -w.
printf '#define A 1\n#define A 2\nint x = A;\n' > note.c
$cc -E note.c -o note.i 2> note.err
check "note written" "$(grep -c 'note:' note.err)" -eq 1
$cc -w -E note.c -o note.i 2> note.err
check "note dropped" ! -s note.err

# An attribute that is refused is the only error of its declaration.
printf '[[gnu::mode(QI)]] int g(void);\nint f(void) { return g(); }\n' > mode.c
$cc -std=c23 -c mode.c 2> mode.err
check "attribute refused" "$(grep -c 'error:' mode.err)" -eq 1

# cpp takes the words of a compiler's line, and only the target's own width.
"$bin/cpp" --target=x86_64 -pipe -s -m64 good.c > /dev/null 2>&1
check "cpp -m64" $? -eq 0
"$bin/cpp" --target=x86_64 -m32 good.c > /dev/null 2>&1
check "cpp -m32" $? -eq 2
"$bin/cpp" -m32 --target=i386 good.c > /dev/null 2>&1
check "cpp -m32 for i386" $? -eq 0

[ $failed -eq 0 ] || exit 1
echo "zcc-failed-source: PASS $checks checks"
