#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Host test of the bc language: builds every source of bc and compares what it
# writes with answers worked out by hand from POSIX.
#
#   sh tests/bc-language-host-test.sh

set -u
cd "$(dirname "$0")/.." || exit 1
mkdir -p build/tmp || exit 1
tmp=$(mktemp -d "${TMPDIR:-build/tmp}/bc-language.XXXXXX") || exit 1
tmp=$(cd "$tmp" && pwd)

cc -std=c99 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -I. -include tests/host-getprogname.h \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    userland/base/bc/*.c userland/base/common/command.c -o "$tmp/bc" || exit 1
cd "$tmp" || exit 1

export ASAN_OPTIONS=detect_leaks=1
checks=0
failed=0

# report NAME WANTED GOT: counts a case and prints it when GOT is not WANTED.
report() {
	checks=$((checks + 1))
	if [ "$2" != "$3" ]; then
		failed=$((failed + 1))
		echo "FAIL $1: wanted [$2], got [$3]"
	fi
}

# check NAME INPUT WANTED: INPUT and WANTED are read by printf; status 0.
check() {
	got=$(printf -- "$2" | timeout 20 ./bc 2>err; echo "status $?"; cat err)
	wanted=$(printf -- "$3"; echo "status 0")
	report "$1" "$wanted" "$got"
}

# error NAME INPUT WANTED-OUTPUT WANTED-STDERR WANTED-STATUS
error() {
	got=$(printf -- "$2" | timeout 20 ./bc 2>err; echo "status $?"; cat err)
	wanted=$(printf -- "$3"; echo "status $5"; printf -- "$4")
	report "$1" "$wanted" "$got"
}

# The operators, and which binds tighter.
check precedence '-2^2;2^3^2;5-2-1;2*3^2\n' '4\n512\n2\n18\n'
check increments 'x=5;x++;x;++x;x+=3;x;(x=2)\n' '5\n6\n7\n10\n2\n'
check compound 'b=1;b*=5;b;b^=2;b;b-=1;b;b/=4;b;b%%=4;b\n' '5\n25\n24\n6\n2\n'
check scales 'scale=1;x=1.239;x*1;x/1;x+0\n' '1.239\n1.2\n1.239\n'
check ibase 'ibase=16;FF;A;ibase=A;10\n' '255\n10\n10\n'
check obase 'obase=16;255;-255\n' 'FF\n-FF\n'
check obase-hundred 'obase=100;obase\n' ' 01 00\n'
check relational '1<2;x=3>4;x;1==1;1!=1\n' '1\n0\n3\n1\n0\n'
check relational-chain '3<2<1;(1<2);x=1<2;x\n' '1\n1\n1\n1\n'
check functions 'length(123.45);scale(1.20);scale=10;sqrt(2)\n' '5\n2\n1.4142135623\n'
check variables 'y;abc_1=4;abc_1\n' '0\n4\n'
check assignments 'a=b=3;a;b\nx+=(y=2);x\n-x++\nx\n-1-(-1)\n' '3\n3\n2\n-2\n3\n0\n'
check special-adjust 'scale++;scale;++scale;scale--;scale;obase+=6;obase\n' '0\n1\n2\n2\n1\n10\n'

# op= takes the variable as it was before the right side ran.
check compound-order 'z=1;z+=(z=5);z;x=8;x/=x++;x\n' '6\n1\n'
check square-root-of-one 'scale=2;sqrt(1);sqrt(0)\n' '1.00\n0\n'

# Long answers are broken after 68 characters.
check fold 'scale=100;1/7\n' '.1428571428571428571428571428571428571428571428571428571428571428571\\\n428571428571428571428571428571428\n'
check fold-integer '2^300\n' '20370359763344860862684456884093781610514683936659362506361404493543\\\n81299763336706183397376\n'

# Values out of range are put back in it.
error scale-negative 'scale=-1;scale\n' '0\n' 'bc: standard input:1: scale out of range, set to 0\n' 0
error ibase-low 'ibase=1;ibase\n' '2\n' 'bc: standard input:1: ibase out of range, set to 2\n' 0
error ibase-high 'ibase=17;ibase\n' '16\n' 'bc: standard input:1: ibase out of range, set to 16\n' 0
error obase-low 'obase=1;obase\n' '10\n' 'bc: standard input:1: obase out of range, set to 2\n' 0
check obase-top 'obase=100;obase=A;obase\n' '10\n'
error obase-high 'obase=100000;obase\n' ' 01 00\n' 'bc: standard input:1: obase out of range, set to 100\n' 0

# A line with an error is dropped, the next is read.
error divide-by-zero '1/0\n5\n' '5\n' 'bc: standard input:1: divide by zero\n' 1
error remainder-by-zero '1;2%%0;3\n4\n' '1\n4\n' 'bc: standard input:1: divide by zero\n' 1
error sqrt-negative 'sqrt(-1)\n4\n' '4\n' 'bc: standard input:1: square root of a negative number\n' 1
error syntax 'scale=5; 1/3\n1 1\n7\n' '.33333\n7\n' 'bc: standard input:2: syntax error\n' 1
error syntax-at-newline '1+\n7\n' '7\n' 'bc: standard input:1: syntax error\n' 1
error assign-sum 'a+1=2\n7\n' '7\n' 'bc: standard input:1: syntax error\n' 1
error assign-group '(x)=2\n7\n' '7\n' 'bc: standard input:1: syntax error\n' 1
error bad-character '1;2 @\n7\n' '7\n' 'bc: standard input:1: syntax error\n' 1
deep=$(awk 'BEGIN { for (i = 0; i < 200; i++) printf "("; printf "1"; for (i = 0; i < 200; i++) printf ")" }')
error deep "$deep\n7\n" '7\n' 'bc: standard input:1: expression too deeply nested\n' 1
check nesting-allowed '((((((((((1))))))))))\n' '1\n'
long=$(awk 'BEGIN { printf "1"; for (i = 0; i < 100000; i++) printf "+1" }')
check long-sum "$long\n" '100001\n'

# Continued lines and comments.
check continued 'x = 3 + \\\n4\nx\n' '7\n'
check continued-number '12\\\n3\n' '123\n'
check comments '/* one\ntwo */ 2 # three\n# only a comment\n' '2\n'
error line-numbers 'x = 3 + \\\n4\n/* a\nb */\n1/0\n' '' 'bc: standard input:5: divide by zero\n' 1
check empty '' ''
check empty-lines '\n;;\n;\n' ''
check no-newline '1+2' '3\n'

# quit ends bc when it is read.
check quit '1;quit;2\n3\n' '1\n'
check quit-alone 'quit\n1\n' ''
error quit-after-error '1/0;quit\n3\n' '' 'bc: standard input:1: divide by zero\n' 1

# Files are read in turn, then standard input, which - stands for once.
printf 'a=5\na\n' >f1
printf 'a+1\n' >f2
report files "$(printf '5\n6\n7\n')" "$(printf 'a+2\n' | ./bc f1 f2 2>&1)"
report dash "$(printf '5\n7\n6\n')" "$(printf 'a+2\n' | ./bc f1 - f2 2>&1)"
printf 'quit\n' >fq
report file-quit "" "$(printf '1\n' | ./bc fq f1)"
printf '1\n1/0\n' >e1
report file-error "$(printf '1\nbc: e1:2: divide by zero\nstatus 1\n')" "$(./bc e1 </dev/null 2>&1; echo "status $?")"
report missing-file "$(printf 'bc: nothing: No such file or directory\nstatus 1\n')" "$(./bc nothing </dev/null 2>&1; echo "status $?")"
report directory "$(printf 'bc: .: Is a directory\nstatus 1\n')" "$(./bc . </dev/null 2>&1; echo "status $?")"
report library "$(printf 'bc: -l math library is not implemented locally\nstatus 2\n')" "$(./bc -l </dev/null 2>&1; echo "status $?")"
report usage "$(printf 'usage: bc [-l] [file ...]\nstatus 2\n')" "$(./bc -z </dev/null 2>&1; echo "status $?")"

# Each line is answered when it comes, before the input ends.
mkfifo in
./bc <in >interactive &
pid=$!
exec 3>in
printf '1+1\n' >&3
waited=0
while [ "$waited" -lt 50 ] && ! grep -q 2 interactive; do
	sleep 0.1
	waited=$((waited + 1))
done
report interactive 2 "$(cat interactive)"
exec 3>&-
wait "$pid"

if [ "$failed" -ne 0 ]; then
	echo "bc-language: FAIL ($failed of $checks)"
	exit 1
fi
echo "bc-language: PASS ($checks cases)"
