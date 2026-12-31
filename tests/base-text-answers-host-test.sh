#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Builds small base utilities on the host and compares their answers with what
# the standard, or the systems they are compared with, give.
#
#   sh tests/base-text-answers-host-test.sh

set -u
root=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$root/build/tmp" || exit 2
work=$(mktemp -d "$root/build/tmp/base-text-answers.XXXXXX") || exit 2
flags="-O1 -Wall -Wextra -Werror -D_GNU_SOURCE -I$root -I$root/userland/base/common -include $root/tests/host-getprogname.h"
common="$root/userland/base/common/command.c $root/userland/base/common/multibyte.c"

for tool in dd fmt paste; do
	${CC:-cc} $flags "$root/userland/base/$tool"/*.c $common -o "$work/$tool" || exit 2
done
${CC:-cc} $flags "$root/userland/base/sccs/main.c" "$root/userland/base/common/sccs.c" $common -o "$work/what" || exit 2
cd "$work" || exit 2

# expect NAME WANTED: compares the standard input with WANTED, whose escapes
# printf reads.  It is the end of a pipe, so it counts in files.
expect() {
	echo x >> checks
	printf "$2" > wanted
	cat > got
	if ! cmp -s wanted got; then
		echo "FAIL: $1: wanted [$(cat wanted)], got [$(cat got)]"
		echo x >> failed
	fi
}

# The units of dd.
head -c 3145728 /dev/zero > zeros
for unit in 1m 1M 1024k 1024K 2kx512 2048b; do
	./dd if=zeros bs=$unit count=2 2>/dev/null | wc -c | tr -d ' ' | expect "dd bs=$unit" '2097152\n'
done
./dd if=zeros bs=1mm 2>/dev/null
echo $? | expect "dd bs=1mm" '1\n'

# fmt fills lines, keeps empty ones, and ends no line with a space.
printf 'a\nb\n' | ./fmt | expect "fmt joins lines" 'a b\n'
printf 'aaa bbb  ccc\nddd\n\n\nlongerword x\n' | ./fmt -w 7 | expect "fmt -w 7" 'aaa bbb\nccc ddd\n\n\nlongerword\nx\n'
printf 'one two' > unended
printf 'three\n' | ./fmt unended - | expect "fmt of two inputs" 'one two three\n'
printf '' | ./fmt | expect "fmt of nothing" ''

# paste without a file reads the standard input.
printf 'a\nb\n' | ./paste -s -d, | expect "paste -s -d," 'a,b\n'
printf 'a\nb\n' | ./paste | expect "paste" 'a\nb\n'

# what names each file, and fails when it found nothing.
printf 'x@(#)hello world\nchar s[] = "@(#)again";\n' > marked
printf 'nothing\n' > plain
{ ./what marked plain; echo $?; } | expect "what" 'marked:\n\thello world\n\tagain\nplain:\n0\n'
{ ./what plain; echo $?; } | expect "what without a string" 'plain:\n1\n'

echo "$(grep -c x checks) checks"
[ ! -e failed ] || exit 1
echo "base-text-answers: PASS"
