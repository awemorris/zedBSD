#!/bin/sh
# Host test of how the run-time loader starts a program and opens an object.
#
#   sh tests/rtld-startup-host-test.sh [WORKDIR]
#
# Builds tests/rtld-startup-host-test.c, which contains src/rtld/rtld.c from
# $TREE (default: this tree), and runs rtld_main(), dlopen() and dlclose() on
# small x86_64 libraries.  Checks the order in which the objects are searched
# (breadth first), which definition a reference and a dlsym() reach, and the
# order in which the constructors and destructors run (an object after what it
# needs).
#
# On an x86_64 Linux host the same libraries are also run under the host's
# loader (tests/rtld-startup-host-peer.c), which must give the same answers.
# The order of the constructors is not compared: only the place of an object
# after its dependencies is fixed.  Needs clang and ld.lld (LD chooses another);
# nothing is removed.  Without a WORKDIR a new directory is made under
# build/tmp, and its path is printed.
#
# Prints PASS or FAIL per check and exits 1 if one failed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
CC=${CC:-clang}
LD=${LD:-ld.lld}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/rtld-startup.XXXXXX")}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
echo "work directory: $WORK"
TMPDIR=$WORK
export TMPDIR

FAILED=0
COUNT=0
HOST=0
if [ "$(uname -sm)" = "Linux x86_64" ]; then
	HOST=1
fi

# Builds the program that holds the loader.
FLAGS="-std=gnu11 -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 -DKERN_UAPI_NATIVE
    -nostdinc -I$TREE -I$TREE/include/libc -I$TREE/include -I$TREE/src
    -ffreestanding -fno-builtin -fno-stack-protector -mgeneral-regs-only
    -O1 -g -Wall -Wextra -Werror"
{ $CC $FLAGS -c "$ROOT/tests/rtld-startup-host-test.c" -o "$WORK/startup.o" &&
    $CC $FLAGS -c "$TREE/src/rtld/string.c" -o "$WORK/string.o" &&
    $CC "$WORK/startup.o" "$WORK/string.o" -o "$WORK/startup" &&
    $CC -std=gnu11 -Wall -Wextra -Werror -c "$ROOT/tests/rtld-startup-host-peer.c" -o "$WORK/peer.o"; } >"$WORK/build.log" 2>&1 || {
	echo "BUILD FAILED"
	cat "$WORK/build.log"
	exit 1
}

# D holds the libraries: the peer knows them by the name of the directory.
D=$WORK/objects
mkdir -p "$D"

# assemble NAME: makes NAME.o from the source on the standard input.
assemble() {
	{
		cat
		printf '\t.section .note.GNU-stack,"",@progbits\n'
	} >"$WORK/$1.s"
	$CC -c "$WORK/$1.s" -o "$WORK/$1.o" || exit 1
}

# value NUMBER: a global integer foo.
value() {
	printf '\t.data\n\t.globl foo\n\t.type foo,@object\n\t.size foo,4\nfoo:\t.long %s\n' "$1"
}

# thread_value NUMBER: a global thread-local integer foo.
thread_value() {
	printf '\t.section .tdata,"awT",@progbits\n\t.globl foo\n\t.type foo,@tls_object\n\t.size foo,4\nfoo:\t.long %s\n' "$1"
}

# getter: a function get() that returns the foo a GOT slot reaches.
getter() {
	printf '\t.text\n\t.globl get\n\t.type get,@function\nget:\tmovq foo@GOTPCREL(%%rip), %%rax\n\tmovl (%%rax), %%eax\n\tret\n'
}

# thread_getter: the same for a thread-local foo.
thread_getter() {
	printf '\t.text\n\t.globl get\n\t.type get,@function\nget:\tsubq $8, %%rsp\n\t.byte 0x66\n\tleaq foo@tlsgd(%%rip), %%rdi\n\t.word 0x6666\n\trex64\n\tcall __tls_get_addr@PLT\n\tmovl (%%rax), %%eax\n\taddq $8, %%rsp\n\tret\n'
}

# writer FUNCTION OFFSET: a function that writes one of the object's two letters
# to descriptor 3 with the host kernel's write.
writer() {
	printf '\t.text\n%s:\tmovl $1, %%eax\n\tmovl $3, %%edi\n\tleaq letters+%s(%%rip), %%rsi\n\tmovl $1, %%edx\n\tsyscall\n\tret\n' "$1" "$2"
}

# library LETTER LINK-ARGUMENTS...: libLETTER.so with the source on the standard
# input; its constructor writes the letter and its destructor the capital one.
library() {
	letter=$1
	shift
	{
		cat
		writer construct 0
		writer destroy 1
		printf '\t.section .init_array,"aw",@init_array\n\t.quad construct\n'
		printf '\t.section .fini_array,"aw",@fini_array\n\t.quad destroy\n'
		printf '\t.section .rodata\nletters:\t.ascii "%s%s"\n' "$letter" "$(printf '%s' "$letter" | tr '[:lower:]' '[:upper:]')"
	} | assemble "lib$letter"
	"$LD" -shared --allow-shlib-undefined -soname "lib$letter.so" -o "$D/lib$letter.so" "$WORK/lib$letter.o" "$@" || exit 1
}

# program NAME OBJECTS...: a program for the loader under test, and the peer
# with the same dependencies for the host's loader.
program() {
	name=$1
	shift
	"$LD" -pie --dynamic-linker /lib/ld.so --export-dynamic --allow-shlib-undefined \
	    -o "$WORK/$name" "$WORK/entry.o" "$@" || exit 1
	[ $HOST = 0 ] || $CC -Wl,--no-as-needed -Wl,--export-dynamic -Wl,--allow-shlib-undefined \
	    -o "$WORK/$name-peer" "$WORK/peer.o" "$@" -ldl || exit 1
}

# result NAME WANTED GOT: one line of the report.
result() {
	COUNT=$((COUNT + 1))
	if [ "$2" = "$3" ]; then
		echo "PASS: $1"
	else
		echo "FAIL: $1: wanted '$2', got '$3'"
		FAILED=$((FAILED + 1))
	fi
}

# opener NAME: a constructor that hands the library's name to hook(), which opens
# it and closes it again, or with an empty name writes the foo of the global
# scope.  It runs before the constructor that writes the letter.
opener() {
	printf '\t.text\ncall_hook:\tsubq $8, %%rsp\n\tleaq hook_name(%%rip), %%rdi\n\tcall hook@PLT\n\taddq $8, %%rsp\n\tret\n\t.section .init_array,"aw",@init_array\n\t.quad call_hook\n\t.section .rodata\nhook_name:\t.asciz "%s"\n' "$1"
}

# run NAME PROGRAM PRELOAD ANSWERS WRITTEN COMMANDS...: starts the program, with
# the PRELOAD list unless it is "-".  ANSWERS is what the commands write, and
# WRITTEN what the constructors and destructors do.  A start that does not end in
# a minute, or ends with a failure, shows its status after the answers.
run() {
	name=$1
	file=$2
	preload=$3
	answers=$4
	written=$5
	shift 5
	if [ "$preload" = - ]; then
		got=$(TEST_LIBRARY_PATH=$D timeout 60 "$WORK/startup" "$WORK/interpreter.so" "$WORK/$file" "$@" 2>"$WORK/err" 3>"$WORK/written")
	else
		got=$(TEST_LIBRARY_PATH=$D TEST_PRELOAD=$preload timeout 60 "$WORK/startup" "$WORK/interpreter.so" "$WORK/$file" "$@" 2>"$WORK/err" 3>"$WORK/written")
	fi
	status=$?
	[ $status = 0 ] || got="$got (status $status)"
	[ ! -s "$WORK/err" ] || got="$got$(cat "$WORK/err")"
	result "$name" "$answers" "$got"
	result "$name, constructors and destructors" "$written" "$(cat "$WORK/written")"

	# The same under the host's loader.
	[ $HOST = 1 ] || return 0
	if [ "$preload" = - ]; then
		got=$(LD_LIBRARY_PATH=$D timeout 60 "$WORK/$file-peer" "$@" 2>&1 3>/dev/null)
	else
		got=$(LD_LIBRARY_PATH=$D LD_PRELOAD=$preload timeout 60 "$WORK/$file-peer" "$@" 2>&1 3>/dev/null)
	fi
	status=$?
	[ $status = 0 ] || got="$got (status $status)"
	result "$name (host loader)" "$answers" "$got"
}

# scope VALUES COMMANDS...: runs the commands in the program that needs no
# library.  oX, OX, nX and NX open libX.so with no flag, RTLD_GLOBAL,
# RTLD_NOLOAD and both.  VALUES is what the other commands write, without the
# words of the opens and closes.
scope() {
	values=$1
	shift
	label="scope: $*"

	# Gives each library that is opened its path.
	left=$#
	while [ $left -gt 0 ]; do
		word=$1
		shift
		case $word in
		[oOnN]?)
			word="${word%?}$D/lib${word#?}.so"
			;;
		esac
		set -- "$@" "$word"
		left=$((left - 1))
	done

	got=$(TEST_LIBRARY_PATH=$D timeout 60 "$WORK/startup" "$WORK/interpreter.so" "$WORK/empty" "$@" 2>"$WORK/err" 3>/dev/null)
	status=$?
	[ $status = 0 ] || got="$got (status $status)"
	[ ! -s "$WORK/err" ] || got="$got$(cat "$WORK/err")"
	result "$label" "$values" "$(printf '%s' "$got" | sed 's/open //g; s/closed //g')"

	# The same under the host's loader.
	[ $HOST = 1 ] || return 0
	got=$(LD_LIBRARY_PATH=$D timeout 60 "$WORK/empty-peer" "$@" 2>&1 3>/dev/null)
	status=$?
	[ $status = 0 ] || got="$got (status $status)"
	result "$label (host loader)" "$values" "$(printf '%s' "$got" | sed 's/open //g; s/closed //g')"
}

echo 'V1 { global: foo; };' >"$WORK/v1.map"

# The file that stands for the loader, and the entry of the programs.  Its
# functions jump to the addresses the test program writes in the words at its
# ELF entry: __tls_get_addr, hook, then dlsym.
printf '\t.text\n\t.globl __tls_get_addr\n\t.type __tls_get_addr,@function\n__tls_get_addr:\tjmp *slot(%%rip)\n\t.globl hook\n\t.type hook,@function\nhook:\tjmp *slot+8(%%rip)\n\t.globl dlsym\n\t.type dlsym,@function\ndlsym:\tjmp *slot+16(%%rip)\n\t.data\n\t.globl slot\n\t.hidden slot\nslot:\t.quad 0, 0, 0\n' | assemble interpreter
"$LD" -shared -Bsymbolic -e slot -soname ld.so -o "$WORK/interpreter.so" "$WORK/interpreter.o" || exit 1
printf '\t.text\n\t.globl _start\n_start:\tud2\n' | assemble entry
value 100 | assemble own

# The libraries.  c, d and p hold a foo without a version; v has foo@V1 and
# reads it with get(), and n does the same without versions.
value 60 | library c
{ :; } | library a "$D/libc.so"
{ value 1; getter; } | library v --version-script="$WORK/v1.map"
{ value 2; getter; } | library n
value 61 | library p

# A deeper graph: q needs r and t, r needs u, t and u need s; q reads foo,
# which t and u define.
{ :; } | library s
value 61 | library t "$D/libs.so"
value 60 | library u "$D/libs.so"
{ :; } | library r "$D/libu.so"
getter | library q "$D/libr.so" "$D/libt.so"

# A cycle: x needs y, and y needs x and v.
{ :; } | library x
{ :; } | library y "$D/libx.so" "$D/libv.so"
{ :; } | library x "$D/liby.so"

# Thread-local: h defines foo and g needs h; w has a foo of its own with a version.
thread_value 60 | library h
{ :; } | library g "$D/libh.so"
{ thread_value 1; thread_getter; } | library w --version-script="$WORK/v1.map"

# f opens and closes itself while its constructor runs; o does the same with d,
# which needs o.
{ value 5; opener libf.so; } | library f
{ value 5; opener libd.so; } | library o
{ :; } | library d "$D/libo.so"
# 6 looks foo up in the global scope while its constructor runs.
{ value 80; opener ""; } | library 6

# For the scopes: e reads foo through a weak reference and has none; j's foo has
# no version and j needs v; l has a foo of the version V1.
{
	printf '\t.weak foo\n\t.text\n\t.globl get\n\t.type get,@function\nget:\tmovq foo@GOTPCREL(%%rip), %%rax\n\ttestq %%rax, %%rax\n\tje 1f\n\tmovl (%%rax), %%eax\n1:\tret\n'
} | library e
value 71 | library j "$D/libv.so"
value 73 | library l --version-script="$WORK/v1.map"
# k's foo has no version in a library that has one (V9); 3 needs k and v.
echo 'V9 { global: bar; };' >"$WORK/v9.map"
{ value 72; printf '\t.globl bar\nbar:\t.long 0\n'; } | library k --version-script="$WORK/v9.map"
{ :; } | library 3 "$D/libk.so" "$D/libv.so"

# i and 1 have ask(), which looks foo up with the value it is given,
# RTLD_DEFAULT, from inside the library.  i has a foo of its own, and 2 needs 1
# and c.
asker() {
	printf '\t.section .rodata\nasked:\t.asciz "foo"\n\t.text\n\t.globl ask\n\t.type ask,@function\nask:\tsubq $8, %%rsp\n\tleaq asked(%%rip), %%rsi\n\tcall dlsym@PLT\n\taddq $8, %%rsp\n\tret\n'
}
{ value 70; asker; } | library i
asker | library 1
{ :; } | library 2 "$D/lib1.so" "$D/libc.so"

# 7 also looks foo up from its destructor, with the value ask() was given, and
# writes "+" when there is one and "-" when not.  It needs c.
{
	printf '\t.section .rodata\nasked:\t.asciz "foo"\nmarks:\t.ascii "+-"\n\t.data\ngiven:\t.quad 0\n\t.text\n\t.globl ask\n\t.type ask,@function\nask:\tmovq %%rdi, given(%%rip)\n\tsubq $8, %%rsp\n\tleaq asked(%%rip), %%rsi\n\tcall dlsym@PLT\n\taddq $8, %%rsp\n\tret\n'
	printf 'ask_at_end:\tsubq $8, %%rsp\n\tmovq given(%%rip), %%rdi\n\tleaq asked(%%rip), %%rsi\n\tcall dlsym@PLT\n\taddq $8, %%rsp\n\tleaq marks(%%rip), %%rsi\n\ttestq %%rax, %%rax\n\tjne 1f\n\tincq %%rsi\n1:\tmovl $1, %%eax\n\tmovl $3, %%edi\n\tmovl $1, %%edx\n\tsyscall\n\tret\n\t.section .fini_array,"aw",@fini_array\n\t.quad ask_at_end\n'
} | library 7 "$D/libc.so"

# 8 needs 9, and 9 needs 7: the root of their group is two steps from 7.
{ :; } | library 9 "$D/lib7.so"
{ :; } | library 8 "$D/lib9.so"

# 4 names t twice among what it needs: it is linked with a stand-in libT.so
# whose name is then made libt.so.
mkdir -p "$WORK/gone"
"$LD" -shared -soname libT.so -o "$WORK/gone/libT.so" "$WORK/libs.o" || exit 1
{ :; } | library 4 "$D/libt.so" "$WORK/gone/libT.so" "$D/libu.so"
LC_ALL=C sed 's/libT\.so/libt.so/' "$D/lib4.so" >"$WORK/lib4.twice" || exit 1
cat "$WORK/lib4.twice" >"$D/lib4.so"

# A library whose dependency is not there when it is opened.
mkdir -p "$WORK/gone"
"$LD" -shared -soname libz.so -o "$WORK/gone/libz.so" "$WORK/libs.o" || exit 1
"$LD" -shared -soname libm.so -o "$D/libm.so" "$WORK/libs.o" --no-as-needed "$D/libs.so" "$WORK/gone/libz.so" || exit 1

# One file under two names: b is another name of t.
"$LD" -shared -soname libb.so -o "$WORK/gone/libb.so" "$WORK/libs.o" || exit 1
ln -s libt.so "$D/libb.so"

# Forty libraries, more than one block of the loader's table holds: the first
# needs c, and the last is like n.
many=
number=10
while [ $number -lt 50 ]; do
	if [ $number = 10 ]; then
		"$LD" -shared -soname "libk$number.so" -o "$D/libk$number.so" "$WORK/entry.o" "$D/libc.so" || exit 1
	elif [ $number = 49 ]; then
		"$LD" -shared -soname "libk$number.so" -o "$D/libk$number.so" "$WORK/libn.o" || exit 1
	else
		"$LD" -shared -soname "libk$number.so" -o "$D/libk$number.so" "$WORK/entry.o" || exit 1
	fi
	many="$many $D/libk$number.so"
	number=$((number + 1))
done

program empty
program v "$D/libv.so"
program v_own "$WORK/own.o" "$D/libv.so"
program av "$D/liba.so" "$D/libv.so"
program va "$D/libv.so" "$D/liba.so"
program an "$D/liba.so" "$D/libn.so"
program q "$D/libq.so"
program tr "$D/libt.so" "$D/libr.so" "$D/libn.so"
program x "$D/libx.so"
program tb "$D/libt.so" "$WORK/gone/libb.so" "$D/libn.so"
program many $many
program gw "$D/libg.so" "$D/libw.so"

# The start of a program.
run "one library" v - "v 1" vV list get
run "the program defines foo" v_own - "v 100" vV list get
run "the first library needs a foo without versions" av - "avc 1" cavVAC list get
run "the second library needs a foo without versions" va - "vac 1" vcaACV list get
run "the same without any version" an - "anc 2" canNAC list get
run "a graph of three levels" q - "qrtus 61" surtqQTRUS list get
run "a library named by the program and by others" tr - "trnsu 61" sturnNRUTS list get
run "one file under two names" tb - "tns 61" stnNTS list get
run "forty libraries" many - "kkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkc 2" cnNC list get
run "a cycle" x - "xyv 1" vyxXYV list get
run "thread-local" gw - "gwh 1" hgwWGH list get

# Preloaded objects.
run "a preloaded foo" v "$D/libp.so" "pv 61" pvVP list get
run "a preloaded object that needs a foo" v "$D/liba.so" "avc 1" cavVAC list get
run "two preloaded objects, the first needs a foo" v "$D/liba.so:$D/libp.so" "apvc 61" capvVPAC list get
run "a preloaded object the program needs too" va "$D/liba.so" "avc 1" cavVAC list get

# Objects opened while the program runs.
run "opened" empty - "open qrtus 61" surtqQTRUS "o$D/libq.so" list g0
run "opened and closed" empty - "open closed " surtqQTRUS "o$D/libq.so" c0 list
run "opened again after a close" empty - "open closed open qrtus 61" surtqQTRUSsurtqQTRUS "o$D/libq.so" c0 "o$D/libq.so" list g1
run "opened, a needed library was open already" empty - "open open tsqru 61" sturqQRUTS "o$D/libt.so" "o$D/libq.so" list g1
run "opened twice, closed once" empty - "open open closed qrtus 61" surtqQTRUS "o$D/libq.so" "o$D/libq.so" c0 list g1
run "closed after another object was opened" empty - "open open closed p" surtqpQTRUSP "o$D/libq.so" "o$D/libp.so" c0 list
run "opened after a foo without versions" empty - "open open pv 1" pvVP "o$D/libp.so" "o$D/libv.so" list g1
run "a cycle, opened" empty - "open xyv 1" vyxXYV "o$D/libx.so" list g0
run "thread-local, opened" empty - "open open 1" hgwWGH "o$D/libg.so" "o$D/libw.so" g1

# A name looked up in an object that was opened: the object, the libraries it
# names, then the ones those name, whatever was opened before.
run "a library that names another twice" empty - "open 4tus 61 none closed " stu44UTS "o$D/lib4.so" list f0 g0 c0 list
run "looked up, two libraries define foo" empty - "open 61" surtqQTRUS "o$D/libq.so" f0
run "looked up, the later definition was opened first" empty - "open open 60 61" surtqQTRUS "o$D/libu.so" "o$D/libq.so" f0 f1
run "looked up, a library two steps away" empty - "open 1 1" vyxXYV "o$D/libx.so" f0 f0
run "looked up, no definition" empty - "open open none 61" spPS "o$D/libs.so" "o$D/libp.so" f0 f1
run "looked up after a close" empty - "open open closed 61" surtqQTRUS "o$D/libr.so" "o$D/libq.so" c0 f1

# A constructor may open and close its own library, or one that needs it: the
# object it runs in stays mapped until the program closes it.
run "a constructor that opens and closes its own library" empty - "+open 5 closed " fF "o$D/libf.so" f0 c0 list
run "a constructor that opens and closes a library that needs it" empty - "+open 5 closed " dDoO "o$D/libo.so" f0 c0 list

# RTLD_GLOBAL puts an object in the global scope before its constructor runs.
# The host's glibc does so only after the constructor, so it is not compared.
got=$(TEST_LIBRARY_PATH=$D timeout 60 "$WORK/startup" "$WORK/interpreter.so" "$WORK/empty" "O$D/lib6.so" 2>&1 3>/dev/null)
result "a constructor of a global library finds its own name there" "80open" "$got"
run "a constructor of a local library does not" empty - "noneopen" 66 "o$D/lib6.so"

# The first object opened takes the place of one that was closed, before an older
# object; its dependencies come after both.  The host's loader has no such places.
got=$(TEST_LIBRARY_PATH=$D "$WORK/startup" "$WORK/interpreter.so" "$WORK/empty" "o$D/libp.so" "o$D/libs.so" c0 "o$D/libq.so" list g2 2>&1 3>/dev/null)
result "opened in the place of a closed object" "open open closed open qsrtu 61" "$got"

# The order of the global scope at the start of a program: the program, the
# preloaded objects, then what they and the program need, breadth first.
run "the global scope of a graph of three levels" q - "qrtus" surtqQTRUS scope
run "the global scope with a repeated library" tr - "trnsu" sturnNRUTS scope
run "the global scope with preloaded objects" v "$D/liba.so:$D/libp.so" "apvc" capvVPAC scope

# The scopes of the objects dlopen() brings in.  The foo of p is 61, c's 60, n's
# 2, v's foo@V1 1, j's 71 without a version, l's foo@V1 73, h's and w's
# thread-local foo 60 and 1.
scope "2" op on g1
scope "61" Op on g1
scope "61" op Op on g2
scope "61" op Np on g2
scope "none" np
scope "0" op oe g1
scope "61" Op oe g1
scope "none none" op d p
scope "61 61" Op d p
scope "60" Oa oe g1
scope "0" oa oe g1
scope "1" op ov g1
scope "61" Op ov g1
scope "1" ol ov g1
scope "73" Ol ov g1
scope "71" oj g0
scope "71 71" Oj ov g0 g1
scope "1 1" ov Oj g0 g1
scope "1" oh ow g1
scope "60" Oh ow g1
scope "0" Op c0 oe g1
scope "60" Op Oc c0 oe g2
scope "60" Op c0 Oc d
scope "60 60" op Oc Op d oe g3
scope "61 61" op Op c1 d oe g2
scope "61 61" Os Op c0 Oc d oe g3
scope "61 61" ou oq g1 f1
scope "2" on v0
scope "none" ok v0
scope "1" ov v0
scope "73" ol v0
scope "1 72" o3 v0 f0

# RTLD_DEFAULT from inside a library searches the global scope, then the group
# the library was opened with; a group whose root is closed leaves its members
# their own.
scope "70" oi a0
scope "61" Op oi a1
scope "none" o1 a0
scope "60" o2 a0
scope "none" oc o1 a1
scope "none" o2 o1 c0 oc a1

# A destructor still reaches what its library needs.
run "a destructor looks up what its library needs" empty - "open 60 closed" c77+C "o$D/lib7.so" a0 c0
run "a destructor below two libraries looks up what its library needs" empty - "open 60 closed" c798897+C "o$D/lib8.so" a0 c0

# A library loaded before keeps the group it came in with: 1, opened alone,
# searches no more when 2, which needs it and c, is opened.  The host's glibc
# adds the later group, so it is not compared.
got=$(TEST_LIBRARY_PATH=$D timeout 60 "$WORK/startup" "$WORK/interpreter.so" "$WORK/empty" "o$D/lib1.so" "o$D/lib2.so" a0 2>&1 3>/dev/null)
result "a library loaded before keeps its group" "open open none" "$got"

# The loader's own file does not join the global scope, even opened by name.
got=$(TEST_LIBRARY_PATH=$D timeout 60 "$WORK/startup" "$WORK/interpreter.so" "$WORK/empty" Old.so scope 2>&1 3>/dev/null)
result "the loader opened as global stays out of the scope" "open " "$got"

# A dependency that is not there fails the dlopen(), with its name in the text.
got=$(TEST_LIBRARY_PATH=$D "$WORK/startup" "$WORK/interpreter.so" "$WORK/empty" "o$D/libm.so" e list 2>&1 3>"$WORK/written")
result "opened, a dependency is not there" 0 $?
result "opened, a dependency is not there, none" yes "$(printf '%s' "$got" | grep -q '^none ' && echo yes)"
result "opened, a dependency is not there, its name" yes "$(printf '%s' "$got" | grep -q 'libz\.so' && echo yes)"
result "opened, a dependency is not there, no constructor" "" "$(cat "$WORK/written")"

# Constructors and threads.  The libraries under $T are scripted: the constructor
# of libX.so does what TEST_SCRIPT says for X, its destructor what it says for the
# capital X (the script is described in the C file).  A thread waits for another
# only where the loader makes it wait, and a script waits for that (W), never for
# a time.  The host's loader is not compared: where a case would never end, or
# an object come back before it is ready, the two differ.
T=$WORK/scripted
mkdir -p "$T"

# scripted_source LETTER: the source of a scripted object, after the source on
# the standard input.  Its constructor calls hook() with "#LETTER", then writes
# the letter; its destructor writes the capital one, then calls hook() with
# "~LETTER".
scripted_source() {
	cat
	printf '\t.text\ncall_constructor:\tsubq $8, %%rsp\n\tleaq name_constructor(%%rip), %%rdi\n\tcall hook@PLT\n\taddq $8, %%rsp\n\tret\n'
	printf 'call_destructor:\tsubq $8, %%rsp\n\tleaq name_destructor(%%rip), %%rdi\n\tcall hook@PLT\n\taddq $8, %%rsp\n\tret\n'
	printf '\t.section .init_array,"aw",@init_array\n\t.quad call_constructor\n'
	printf '\t.section .fini_array,"aw",@fini_array\n\t.quad call_destructor\n'
	printf '\t.section .rodata\nname_constructor:\t.asciz "#%s"\nname_destructor:\t.asciz "~%s"\n' "$1" "$1"
	writer construct 0
	writer destroy 1
	printf '\t.section .init_array,"aw",@init_array\n\t.quad construct\n'
	printf '\t.section .fini_array,"aw",@fini_array\n\t.quad destroy\n'
	printf '\t.section .rodata\nletters:\t.ascii "%s%s"\n' "$1" "$(printf '%s' "$1" | tr '[:lower:]' '[:upper:]')"
}

# scripted LETTER LINK-ARGUMENTS...: $T/libLETTER.so, a scripted library.
scripted() {
	letter=$1
	shift
	scripted_source "$letter" | assemble "th$letter"
	"$LD" -shared --allow-shlib-undefined -soname "lib$letter.so" -o "$T/lib$letter.so" "$WORK/th$letter.o" "$@" || exit 1
}

# scripted_program NAME OBJECTS...: a program for the loader under test alone.
scripted_program() {
	name=$1
	shift
	"$LD" -pie --dynamic-linker /lib/ld.so --export-dynamic --unresolved-symbols=ignore-all \
	    -o "$WORK/$name" "$WORK/entry.o" "$@" || exit 1
}

# threaded NAME PROGRAM SCRIPT ANSWERS WRITTEN ORDER COMMANDS...: runs the
# program with the script, at most ten seconds.  ANSWERS is what the script and
# the commands write, with each run of spaces and new lines as one space.
# WRITTEN is what the constructors and destructors write, in their order when
# ORDER is "exact", and sorted when it is "sorted", for the cases in which two
# threads run them side by side; "-" leaves it out.
threaded() {
	name=$1
	file=$2
	script=$3
	answers=$4
	written=$5
	order=$6
	shift 6
	got=$(TEST_LIBRARY_PATH=$T TEST_SCRIPT=$script timeout ${LIMIT:-10} "$WORK/startup" "$WORK/interpreter.so" "$WORK/$file" "$@" 2>"$WORK/err" 3>"$WORK/written")
	status=$?
	got=$(printf '%s' "$got" | tr '\n' ' ' | tr -s ' ')
	got=${got% }
	[ $status = 0 ] || got="$got (status $status)"
	[ ! -s "$WORK/err" ] || got="$got$(cat "$WORK/err")"
	result "$name" "$answers" "$got"
	[ "$written" != - ] || return 0
	effects=$(cat "$WORK/written")
	[ "$order" != sorted ] || effects=$(printf '%s' "$effects" | fold -w1 | LC_ALL=C sort | tr -d '\n')
	result "$name, constructors and destructors" "$written" "$effects"
}

# t and u need s; d needs o; p and z need a, which needs b; w and c stand alone,
# c with a foo; g and h open each other.  x needs y and v, y needs x, and q
# needs x.  libe.so is another name of libs.so.
{ :; } | scripted s
{ :; } | scripted t "$T/libs.so"
{ :; } | scripted u "$T/libs.so"
{ :; } | scripted o
{ :; } | scripted d "$T/libo.so"
{ :; } | scripted g
{ :; } | scripted h
value 60 | scripted c
{ :; } | scripted w
{ :; } | scripted b
{ :; } | scripted a "$T/libb.so"
{ :; } | scripted p "$T/liba.so"
{ :; } | scripted z "$T/liba.so"
{ :; } | scripted v
{ :; } | scripted x
{ :; } | scripted y "$T/libx.so"
{ :; } | scripted x "$T/liby.so" "$T/libv.so"
{ :; } | scripted q "$T/libx.so"
ln -s libs.so "$T/libe.so"

# A program with a constructor of its own, r.
{ :; } | scripted_source r | assemble own_constructor
scripted_program sp_a "$T/liba.so"
scripted_program sp_aw "$T/liba.so" "$T/libw.so"
scripted_program sp_z "$T/libz.so"
scripted_program sp_x "$T/libx.so"
scripted_program sp_r "$WORK/own_constructor.o" "$T/liba.so"

# Threads that open at once.  The constructor of s waits until the other thread
# waits for it, which then comes back only once s has ended.
threaded "threads: two open what needs a new library" empty \
	"m:t1t2j1j2;1:ot;2:ou;s:W;t:ns;u:ns" "end" STUstu sorted
threaded "threads: two open the same new library" empty \
	"m:t1t2j1j2;1:ot;2:ot;s:W;t:ns" "end" STst sorted
threaded "threads: one opens the library the other needs" empty \
	"m:t1t2j1j2;1:ot;2:os;s:W;t:ns" "end" STst sorted
threaded "threads: one opens what the constructor of another opened" empty \
	"m:ooj2;o:Odt2W;2:od" "end" doDO exact

# The finalizers run in the reverse of the order in which the constructors
# started, so what a constructor opened and kept goes first.
threaded "a library a constructor keeps open is finalized first" empty \
	"m:oo;o:Od" "end" doDO exact

# Two constructors open each other: neither thread may wait for ever, and either
# may come back before the other has ended.
threaded "threads: two constructors open each other" empty \
	"m:t1t2j1j2;1:Og;2:Oh;g:ihOh;h:igOg" "end" GHgh sorted

# A constructor may wait for a thread that does work of its own with the loader.
threaded "threads: a constructor waits for a thread with work of its own" empty \
	"m:ot;s:t1j1;1:kc" "end" cCstTS exact

# At the start of the program a thread a constructor waits for opens what needs
# the library being started: it goes on, and sees that library unfinished.
threaded "start: a waited thread opens what needs the library" sp_a \
	"a:t1j1;1:op" "1p-early:a end" bpaPAB exact
threaded "start: a waited thread opens what needs a library not yet started" sp_a \
	"b:t1j1;1:op" "1p-early:b end" apbPAB exact
threaded "start: a constructor opens a library not yet started" sp_aw \
	"a:ow" "end" bwaWAB exact
threaded "start: a constructor opens what needs it" sp_z \
	"a:oz" "az-early:a end" bzaZAB exact
threaded "start: a waited thread opens what needs the running library" sp_z \
	"a:t1j1;1:oz" "1z-early:a end" bzaZAB exact
threaded "start: a constructor of a cycle waits for a thread" sp_x \
	"y:t1j1;1:oq" "1q-early:y end" vxqyQXVY exact
threaded "start: a thread opens the running library of a cycle" sp_x \
	"y:t1j1;1:oy" "1y-early:y end" vxyXVY exact
threaded "start: a constructor opens the program" sp_r \
	"a:P;r:na" "end" barRAB exact

# A constructor that ends the process: its own destructor does not run.
threaded "exit in a constructor" empty "m:ot;t:x" "exit" sS exact

# A fork while another thread runs the constructor of s: in the child s counts
# as started, is not started again, and its destructor does not run.
threaded "fork: the child opens what needs the library of another thread" empty \
	"m:t1isfou;1:ot;s:h" "mu-early:s end parent" uU exact
threaded "fork: the child exits" empty \
	"m:oot1isfx;1:ot;s:h" "exit parent" oO exact
threaded "fork: while a thread waits for the constructor" empty \
	"m:t1ist2Wfou;1:ot;2:ou;s:h" "mu-early:s end parent" uU exact

# A fork inside a constructor: the child's thread runs it on.
threaded "fork in a constructor: the child opens what needs it" empty \
	"m:ot;s:fOu" "end parent" ustTUS exact
threaded "fork in a constructor: a thread of the child waits for it" empty \
	"m:otj2;s:ft2W;2:ou" "end parent" STUstu sorted

# A destructor at exit opens a library whose destructors ran, by its path or by
# another name of its file: its constructor does not run again.
threaded "exit: a destructor opens a finalized library" empty \
	"m:ooot;O:Os" "end" ostTSO exact
threaded "a library opened again by another name" empty \
	"m:otOe" "end" stTS exact
threaded "exit: a destructor opens a finalized library by another name" empty \
	"m:ooot;O:Oe" "end" ostTSO exact

# While dlclose() runs a destructor, a thread it waits for closes another
# library: that close does not wait, and the library goes after the destructor.
threaded "unload: a destructor waits for a thread that closes" empty \
	"S:t1j1;1:kc" "end open closed" sScC exact "o$T/libs.so" c0 list

# A fork inside a destructor: parent and child both go on unloading.
threaded "unload: a destructor forks" empty \
	"S:F" "end open open closed closed parent closed closed" wsSWW exact "o$T/libw.so" "o$T/libs.so" c1 c0 list

# A fork while another thread runs a destructor: the child unloads what that
# thread left, and what is closed later.
threaded "unload: a fork while another thread runs a destructor" empty \
	"m:t1dcf;1:kc;C:h" "end open closed parent" cCwW exact "o$T/libw.so" c0 list

# A destructor that ends the process is not run again, nor is one another thread
# runs.
threaded "unload: a destructor ends the process" empty \
	"S:x" "end open open exit" wsSW exact "o$T/libw.so" "o$T/libs.so" c1
threaded "unload: exit while another thread runs a destructor" empty \
	"m:owt1dcx;1:kc;C:h" "exit" wcCW exact

# The destructor of x opens y, which needs x: y and what it needs stay.
threaded "unload: a destructor opens the other half of its cycle" empty \
	"X:Oy" "end open closed xyv" yvxXVY exact "o$T/libx.so" c0 list

# Many rounds of two threads that open t and u at once, with a constructor of s
# that lasts and with one that does not.
threaded "threads: 200 rounds with a slow constructor" empty \
	"s:z" "end rounds=200 twice=0 never=0 early=0 broken=0" - exact r200
LIMIT=120
threaded "threads: 20000 rounds" empty \
	"m:" "end rounds=20000 twice=0 never=0 early=0 broken=0" - exact r20000
LIMIT=10

echo "$COUNT checks, $FAILED failed"
[ "$FAILED" -eq 0 ] || exit 1
exit 0
