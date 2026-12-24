#!/bin/sh
# Builds the zedBSD sh (userland/base/sh) for the host and checks that its
# locale follows its variables: a change of LANG or LC_* selects the locale
# again, ${#x}, ${x:o:l}, patterns and case count the same characters, and the
# words of later commands are read the same way.
#
#   sh tests/sh-locale-host-test.sh [SRC [WORKDIR]]
#
# SRC is the directory of the sh sources (default userland/base/sh), WORKDIR is
# where the shim headers, objects and the shell binary go (default
# build/tmp/sh-locale).  Needs cc, libreadline and a host C library with the
# C.UTF-8 locale.  The locale the shell starts with when no variable is set is
# not checked: the host's C library chooses C there, not the library of the
# tree.  The one it selects after a change leaves none set is its own and is
# checked.  The expected values are derived by hand: x is a, a Japanese letter
# of three bytes (E3 81 82), and b, so it has 5 bytes and 3 characters.
# The last line is `sh-locale-host-test: PASS` or `FAIL`.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=${1:-$ROOT/userland/base/sh}
WORK=${2:-$ROOT/build/tmp/sh-locale}
SH=$WORK/sh
mkdir -p "$WORK/shim/uapi" "$WORK/obj" || exit 2

# Stands in for the two zedBSD headers the host's libc does not have.
printf '#define KERN_CONSOLE_CLEAR 0\n' > "$WORK/shim/uapi/console.h"
printf '#include <stdio_ext.h>\n#define fpurge __fpurge\n' > "$WORK/shim/compat.h"

# Builds every source of the shell into one binary.
objects=
for source in "$SRC"/*.c; do
	object=$WORK/obj/$(basename "$source" .c).o
	cc -g -std=gnu11 -D_GNU_SOURCE -include stdio.h -include stddef.h \
		-include "$WORK/shim/compat.h" -I"$WORK/shim" -I"$ROOT" \
		-c "$source" -o "$object" || { echo "build failed: $source"; exit 2; }
	objects="$objects $object"
done
cc $objects -lreadline -o "$SH" || { echo "link failed"; exit 2; }

failures=0

# check NAME EXPECTED ACTUAL: compares the two and counts a failure.
check() {
	if [ "$2" = "$3" ]; then
		echo "PASS $1"
	else
		echo "FAIL $1: expected [$2] got [$3]"
		failures=$((failures + 1))
	fi
}

# run LANG SCRIPT: runs the script in the shell under test with only LANG set,
# after x is given its value, with a time limit.
run() {
	timeout 20 env -i PATH=/usr/bin:/bin LANG="$1" "$SH" -c 'x=$(printf "a\343\201\202b")
'"$2" 2>&1
}

out=$(run C.UTF-8 'echo ${#x} "[${x:1:1}]"')
check "T1 characters of a UTF-8 locale" "3 [あ]" "$out"

out=$(run C.UTF-8 'LC_ALL=C; y=${x:1:1}; echo ${#x} ${#y}')
check "T2 LC_ALL=C after the start counts bytes" "5 1" "$out"

out=$(run C.UTF-8 'LC_ALL=C; unset LC_ALL; echo ${#x}')
check "T3 unset LC_ALL returns to LANG" "3" "$out"

out=$(run C 'echo ${#x}; LC_CTYPE=C.UTF-8; echo ${#x}; LC_ALL=; echo ${#x}; LANG=C; echo ${#x}')
check "T4 the category variable before LANG, an empty LC_ALL skipped" "5
3
3
3" "$out"

out=$(run C.UTF-8 'f() { local LC_ALL=C; echo ${#x}; }; f; echo ${#x}')
check "T5 a local LC_ALL lasts as long as the function" "5
3" "$out"

out=$(run C.UTF-8 '( LC_ALL=C; echo ${#x} ); echo ${#x}')
check "T6 a subshell keeps its change to itself" "5
3" "$out"

# command keeps an assignment before the special builtin eval from lasting.
out=$(run C.UTF-8 'LC_ALL=C command eval "echo \${#x}"; echo ${#x}')
check "T7 an assignment before a builtin lasts as long as it" "5
3" "$out"

out=$(run C.UTF-8 'LC_ALL=xx_XX.nosuch; echo ${#x}')
check "T8 a name that cannot be selected gives the C locale" "5" "$out"

out=$(run C.UTF-8 'LC_TIME=xx_XX.nosuch; echo ${#x}; LC_TIME=C; echo ${#x}')
check "T9 a bad category leaves all of the locale in C" "5
3" "$out"

out=$(run C.UTF-8 'LC_ALL=C; LANG=C.UTF-8; echo ${#x}')
check "T10 LC_ALL over LANG" "5" "$out"

out=$(run C 'LC_ALL=C.UTF-8; LANG=C; echo ${#x}')
check "T11 LC_ALL over LANG, the other way" "3" "$out"

out=$(run C.UTF-8 'y=$(printf "a\200b\377"); echo ${#y}')
check "T12 a byte that is no character is one of its own" "4" "$out"

out=$(run C.UTF-8 'case $x in a?b) echo match;; *) echo no;; esac
LC_ALL=C
case $x in a?b) echo match;; *) echo no;; esac')
check "T13 case follows the locale" "match
no" "$out"

out=$(run C.UTF-8 'z=${x%??}; LC_ALL=C; w=${x%??}; echo ${#z} ${#w}')
check "T14 a suffix pattern follows the locale" "1 3" "$out"

# T15: the words of a command are read the same way whatever the locale: an
# ideographic space and a no-break space are letters of a word, and $ before a
# letter that is not of the portable set names no variable.
out=$(run C 'LC_ALL=C.UTF-8
printf "[%s]" aあ　b c d; echo " $é"
eval "printf \"[%s]\" aあ　b c d; echo \" \$é\""
LC_ALL=C
printf "[%s]" aあ　b c d; echo " $é"
eval "printf \"[%s]\" aあ　b c d; echo \" \$é\""')
check "T15 commands are read the same after a change" "[aあ　b][c d] \$é
[aあ　b][c d] \$é
[aあ　b][c d] \$é
[aあ　b][c d] \$é" "$out"

out=$(run C 'unset LANG; echo ${#x}')
check "T16 with no locale variable left the locale is C.UTF-8" "3" "$out"

if [ "$failures" -eq 0 ]; then
	echo "sh-locale-host-test: PASS"
	exit 0
fi
echo "sh-locale-host-test: FAIL ($failures)"
exit 1
