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
root=$(pwd)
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

# Statements, loops and functions.
check for 'for(i=0;i<3;i++)i\n' '0\n1\n2\n'
check while-break 'i=3;while(i>0){i=i-1;if(i==1)break;i}\n' '2\n'
check if-else 'if(1<2){1;2}else 3\nif(1>2)1 else 3\n' '1\n2\n3\n'
check inner-break 'while(1){while(1)break;7;break}\n' '7\n'
check continue 'for(;;){x=x+1;if(x<3)continue;break}\nx\n' '3\n'
check for-empty 'for(i=0;i<3;i++);i\n' '3\n'
check arrays-by-value 'define g(a[]){auto i;a[0]=9;return(i)}\nb[0]=1;g(b[]);b[0]\n' '0\n1\n'
check array-argument 'define h(a[]){return(a[1])}\nb[1]=4;h(b[])\n' '4\n'
check autos 'define f(x){auto y;y=x;x=x+1;return(x*y)}\nf(3);f(f(1))\n' '12\n6\n'
check no-value 'define v(){return}\nv();x=v();x\n' '0\n0\n'
check end-of-body 'define v(){1}\nv()\ndefine w(){return()}\nw()\n' '1\n0\n0\n'
check return-bare 'define f(x){return x+1}\nf(1)\n' '2\n'
check arrays 'a[3]=4;a[3]++;a[3];a;a[9]\n' '4\n5\n0\n0\n'
check element-index-once 'i=0;a[i++]+=5;i;a[0]\n' '1\n5\n'
check dynamic-scope 'define f(){return(x)}\ndefine g(){auto x;x=5;return(f())}\nx=1;g();f();x\n' '5\n1\n1\n'
check factorial 'define f(n){if(n<=1)return(1);return(n*f(n-1))}\nf(20)\n' '2432902008176640000\n'
check factorial-spaced 'define f(n){ if(n<2) return(1); return(n*f(n-1)); }\nf(5)\n' '120\n'
check factorial-lines 'define f(n)\n{\n\tif (n < 2) return (1);\n\treturn (n * f(n - 1));\n}\nf(5)\n' '120\n'
check factorial-braces 'define f(n){ if(n<2) { return(1); } else { return(n*f(n-1)); } }\nf(5)\n' '120\n'
check nested-line 'define f(n){ auto i,s; for(i=0;i<n;i++) { if(i==2) continue; while(s<9) { s+=i+1; if(s>3) break; }; }; return(s); }\nf(5)\n' '10\n'
check nested-lines 'define f(n) {\n  auto i, s\n  for (i = 0; i < n; i++) {\n    if (i == 2) continue\n    while (s < 9) {\n      s += i + 1\n      if (s > 3) break\n    }\n  }\n  return (s)\n}\nf(5)\n' '10\n'
check dangling-else 'if(1) if(0) 1 else 2\n' '2\n'
check strings '"hi";"a\nb";5\n' 'hia\nb5\n'
check redefine 'define f(){return(1)}\nf()\ndefine f(){return(2)}\nf()\n' '1\n2\n'
check parentheses-lines '(1+\n2)\n' '3\n'
check many-lines 'define f(x) {\n  auto y\n  y = x\n  if (y > 0)\n    y = y + 1\n  return(y)\n}\nif (f(1) == 2)\n{\n  9\n}\nwhile (0)\n1\n2\n' '9\n2\n'
check deep-recursion 'define r(n){if(n==0)return(0);return(r(n-1)+1)}\nr(900)\nr(999)\n' '900\n999\n'
error too-deep 'define r(n){if(n==0)return(0);return(r(n-1)+1)}\nr(1000);1\n5\n' '5\n' 'bc: standard input:1: too many nested calls\n' 1
error index-low 'a[-1];7\n8\n' '8\n' 'bc: standard input:1: array index out of range\n' 1
error index-high 'a[2048]=1;7\n8\n' '8\n' 'bc: standard input:1: array index out of range\n' 1
check index-top 'a[2047]=1;a[2047]\n' '1\n'
error no-function 'g(1)\n5\n' '5\n' 'bc: standard input:1: function not defined\n' 1
error arity 'define f(x){return(x)}\nf(1,2)\n5\n' '5\n' 'bc: standard input:2: wrong number of arguments\n' 1
error argument-kind 'define f(x){return(x)}\nf(a[])\n5\n' '5\n' 'bc: standard input:2: wrong kind of argument\n' 1
error array-value 'x=a[]\n5\n' '5\n' 'bc: standard input:1: syntax error\n' 1
error stray-break 'break\n5\n' '5\n' 'bc: standard input:1: syntax error\n' 1
error stray-return 'return(1)\n5\n' '5\n' 'bc: standard input:1: syntax error\n' 1
error stray-else 'if(0)1\nelse 2\n5\n' '5\n' 'bc: standard input:2: syntax error\n' 1
error body-unfinished 'define f(){\n1\n' '' 'bc: standard input:3: syntax error\n' 1
check quit-in-function '1\ndefine f(){quit}\n2\n' '1\n'
check quit-in-block 'if(0){quit}\n3\n' ''
check locals-restored 'define f(x){auto a[];a[0]=x;return(a[0])}\na[0]=1;x=2;f(7);a[0];x\n' '7\n1\n2\n'
error error-restores 'define f(x){return(1/0)}\nx=4;f(9)\nx\n' '4\n' 'bc: standard input:1: divide by zero\n' 1

# Calls whose statements nest deeply stop with an error, not a crash, in a
# build without sanitizers on the usual 8 MiB stack.
cc -std=c99 -D_GNU_SOURCE -O2 -I"$root" -include "$root/tests/host-getprogname.h" \
    "$root"/userland/base/bc/*.c "$root/userland/base/common/command.c" -o "$tmp/bc-plain" || exit 1
negations=$(printf -- '-(%.0s' $(seq 60))
closing=$(printf ')%.0s' $(seq 60))
body="${negations}r(n-1)${closing}"
got=$(printf 'define r(n){if(n==0)return(0);return(%s)}\nr(999)\n5\n' "$body" |
    (ulimit -s 8192; timeout 20 ./bc-plain 2>err; echo "status $?"; cat err))
wanted=$(printf '5\nstatus 1\nbc: standard input:1: too many nested calls\n')
report deep-nesting "$wanted" "$got"

# The math library: the values of the table of the functions.
library() {
	got=$(printf -- "$2" | timeout 60 ./bc -l 2>err; echo "status $?"; cat err)
	wanted=$(printf -- "$3"; echo "status 0")
	report "$1" "$wanted" "$got"
}
library scale 'scale\n' '20\n'
library six 's(1);c(1);a(1);l(2);e(1);j(0,1)\n' '.84147098480789650665\n.54030230586813971740\n.78539816339744830961\n.69314718055994530941\n2.71828182845904523536\n.76519768655796655144\n'
library zeros 'c(0);e(0);l(1);s(0);a(0)\n' '1.00000000000000000000\n1.00000000000000000000\n0\n0\n0\n'
library exponential 'e(10);e(-5);e(.5)\n' '22026.46579480671651695790\n.00673794699908546709\n1.64872127070012814684\n'
library arctangent 'a(100);a(.2);a(-1)\n' '1.56079666010823138102\n.19739555984988075837\n-.78539816339744830961\n'
library sine-bessel 's(100);j(3,2.5);j(1,2);j(-1,2)\n' '-.50636564110975879365\n.21660039103911352476\n.57672480775687338720\n-.57672480775687338720\n'
library logarithm 'l(.001);l(10)\n' '-6.90775527898213705205\n2.30258509299404568401\n'
library logarithm-domain 'l(0);l(-1)\n' '-99999999999999999999.00000000000000000000\n-99999999999999999999.00000000000000000000\n'
library scale-thirty 'scale=30;a(1)*4;e(1);l(10)\n' '3.141592653589793238462643383276\n2.718281828459045235360287471352\n2.302585092994045684017991454684\n'
library scale-kept 'scale=5;s(1);scale\n' '.84147\n5\n'
library ibase 'ibase=16;e(1);l(2);ibase\n' '2.71828182845904523536\n.69314718055994530941\n16\n'
library names-kept 'x=1;z=2;n=3;r=4;s=5;t=6;p=7;q=8;i=9;w=10;m=11;f=12;y=13;v=14\nx[0]=1\nk=s(9)+c(2)+a(3)+l(4)+e(5)+j(6,7)\nx;z;n;r;s;t;p;q;i;w;m;f;y;v;x[0];scale;ibase\n' '1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n11\n12\n13\n14\n1\n20\n10\n'
printf 'x=2\ndefine e(x){return(x+1)}\ne(x);s(0)\n' > over.bc
report library-files '3
0' "$(timeout 60 ./bc -l over.bc </dev/null 2>&1)"
report library-host ok "$(/usr/bin/python3 -I "$root/tests/bc-language-host-test-library.py" "$tmp/bc-plain")"

# An interrupt at a terminal ends the line, not bc.
report interrupt ok "$(/usr/bin/python3 -I "$root/tests/bc-language-host-test-tty.py" ./bc)"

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
