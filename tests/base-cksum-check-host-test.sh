#!/bin/sh
# Builds cksum for the host and compares sha256sum and sha256sum -c with the
# host's GNU sha256sum: escaped names, warnings after each list, blanks before
# a line, and - in a list.
#   sh tests/base-cksum-check-host-test.sh
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname "$0")/.." || exit 1
top=$PWD
work=${TMPDIR:-$top/build/tmp}/base-cksum-check.$$
mkdir -p "$work/bin" "$work/files" || exit 1

# The program under the name sha256sum, for that is how it is started.
${CC:-cc} -std=gnu99 -Wall -Wextra -Werror -fsanitize=address,undefined \
	-fno-sanitize-recover=all -I"$top" -include tests/host-getprogname.h \
	userland/base/cksum/main.c userland/base/common/sha256.c \
	-o "$work/bin/sha256sum" || { echo "FAIL (build)"; exit 1; }
cd "$work/files" || exit 1
fails=0

# compare NAME INPUT ARGS...: standard output and error in one stream, and the status.
compare() {
	name=$1; input=$2; shift 2
	LC_ALL=C sha256sum "$@" <"$input" >../want 2>&1; echo "status $?" >>../want
	sed "s/'standard input'/standard input/" ../want >../want.plain
	../bin/sha256sum "$@" <"$input" >../got 2>&1; echo "status $?" >>../got
	if cmp -s ../want.plain ../got; then
		return
	fi
	echo "FAIL $name"; diff ../want.plain ../got
	fails=$((fails + 1))
}

# The files, some with names to escape, and the lists.
printf one >f
printf two >"$(printf 'a\rb')"
printf three >"$(printf 'a\nb\\c')"
sum=$(LC_ALL=C sha256sum f | cut -c1-64)
wrong=$(printf '%s' "$sum" | tr 0-9a-f 1-9a-f0)
LC_ALL=C sha256sum f a* >good
printf '%s  f\nbad\n' "$sum" >list1
printf 'x\ny\n%s  missing\n%s  f\n%s  f\n' "$sum" "$sum" "$wrong" >list2
printf ' \t%s  f\n' "$sum" >blanks
printf '%s  -\n%s  f\n' "$sum" "$sum" >dash
printf '%s  -\n' "$sum" >dashonly
printf 'nothing\n' >none

compare names /dev/null f a*
compare good /dev/null -c good
compare lists /dev/null -c list1 list2 none good
compare blanks /dev/null -c blanks
compare dash-from-file f -c dash
compare dash-from-stdin dash -c
compare dash-only dashonly -c

if [ "$fails" -ne 0 ]; then
	echo "base-cksum-check-host-test: FAIL ($fails)"
	exit 1
fi
echo "base-cksum-check-host-test: PASS"
