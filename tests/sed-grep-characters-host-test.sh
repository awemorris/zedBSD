#!/bin/sh
# Builds sed and grep on the host and checks them on characters of several
# bytes in a UTF-8 locale: sed's y and its case conversions, and grep -F -i.
#
#   sh tests/sed-grep-characters-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp" || exit 2
if [ $# -ge 1 ]; then
	WORK=$1
	mkdir -p "$WORK" || exit 2
else
	WORK=$(mktemp -d "$ROOT/build/tmp/sed-grep-characters.XXXXXX") || exit 2
fi
export TMPDIR="$WORK"

CC=${CC:-cc}
FLAGS="-O1 -Wall -Wextra -Werror -D_GNU_SOURCE -I$ROOT -I$ROOT/userland/base/common -include $ROOT/tests/host-getprogname.h -fsanitize=address,undefined -fno-sanitize-recover=all"
COMMON="$ROOT/userland/base/common/command.c $ROOT/userland/base/common/multibyte.c"
for tool in sed grep; do
	$CC $FLAGS "$ROOT/userland/base/$tool"/*.c $COMMON -o "$WORK/$tool" || exit 2
done
export ASAN_OPTIONS=detect_leaks=0

bad=0
all=0

# Runs a tool on a line of input and compares what it writes.
check() {
	locale=$1
	want=$2
	input=$3
	tool=$4
	shift 4
	all=$((all + 1))
	got=$(printf '%s\n' "$input" | LC_ALL=$locale "$WORK/$tool" "$@" 2>&1)
	if [ "$got" != "$want" ]; then
		bad=$((bad + 1))
		echo "FAIL $locale $tool $*: [$got], expected [$want]"
	fi
}

check C.UTF-8 'いうう愛 b' 'あいう愛 b' sed 'y/あい/いう/'
check C.UTF-8 'ete' 'été' sed 'y/é/e/'
check C.UTF-8 'zé' 'aé' sed 'y/a/z/'
check C.UTF-8 'é/1' 'a/b' sed 'y/ab/é1/'
check C.UTF-8 "sed: -e expression #1, char 9: strings for \`y' command are different lengths" 'x' sed 'y/あ/ab/'
check C 'xbc' 'abc' sed 'y/a/x/'
check C.UTF-8 'ÉTÉ あ' 'été あ' sed 's/.*/\U&/'
check C.UTF-8 'Été' 'été' sed 's/é/\u&/'
check C.UTF-8 'é-ÉÉ-X' 'x' sed 's/x/é-\UÉé\E-X/'
check C.UTF-8 'été ÉT' 'ÉTÉ ÉT' sed 's/[^ ]*/\L&/'
check C 'ABC' 'abc' sed 's/.*/\U&/'
check C.UTF-8 'É.t*' 'É.t*' grep -F -i 'é.T*'
check C.UTF-8 '' 'Ét' grep -F -i 'é.t*'
check C.UTF-8 'É' 'xÉy' grep -oFi 'é'
check C.UTF-8 'ÉTÉ' 'ÉTÉ étés' grep -oFiw 'été'
check C.UTF-8 '' 'É' grep -F 'é'
check C.UTF-8 'ABC' 'ABC' grep -Fi 'abc'

if [ "$bad" -ne 0 ]; then
	echo "sed-grep-characters-host-test: FAIL ($bad of $all)"
	exit 1
fi
echo "sed-grep-characters-host-test: PASS ($all checks)"
