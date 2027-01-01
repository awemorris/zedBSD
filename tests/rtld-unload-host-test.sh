#!/bin/sh
# Host test of what the run-time loader keeps and what it lets go.
#
#   sh tests/rtld-unload-host-test.sh [WORKDIR]
#
# Runs the loader of $TREE (default: this tree) in tests/rtld-startup-host-test.c
# on small x86_64 libraries.  Checks that dlclose() leaves a library mapped while
# a reference of another object is bound to it, that it unloads one that nothing
# uses any more, a cycle included, that a later dlopen() does not look again for
# what a loaded library needs, and that a dlopen() that fails returns NULL and
# leaves the process as it was.  Checks too that a library held for a
# destructor still to run stays mapped, and that releasing the hold unloads
# nothing by itself: the next dlclose() does.  Checks that RTLD_NOLOAD finds a
# loaded library by its file, whatever path names it, and maps nothing, and last
# that the end of a thread frees its thread-local storage whole while another
# thread replaces the library.
#
# On an x86_64 Linux host the same libraries are also run under the host's
# loader (tests/rtld-startup-host-peer.c), which must give the same answers.
# Needs clang and ld.lld (LD chooses another); nothing is removed.  Without a
# WORKDIR a new directory is made under build/tmp, and its path is printed.
#
# Prints PASS or FAIL per check and exits 1 if one failed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ulimit -c 0
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
CC=${CC:-clang}
LD=${LD:-ld.lld}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/rtld-unload.XXXXXX")}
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

# caller SECTION FUNCTION: calls FUNCTION from the constructors (init) or the
# destructors (fini).
caller() {
	printf '\t.text\ncall_%s:\tsubq $8, %%rsp\n\tcall %s@PLT\n\taddq $8, %%rsp\n\tret\n\t.section .%s_array,"aw",@%s_array\n\t.quad call_%s\n' "$2" "$2" "$1" "$1" "$2"
}

# closer NAME: a destructor that hands the library's name to hook(), which opens
# it and closes it again, and then writes ".".
closer() {
	printf '\t.text\ncall_hook:\tsubq $8, %%rsp\n\tleaq hook_name(%%rip), %%rdi\n\tcall hook@PLT\n\taddq $8, %%rsp\n\tmovl $1, %%eax\n\tmovl $3, %%edi\n\tleaq hook_mark(%%rip), %%rsi\n\tmovl $1, %%edx\n\tsyscall\n\tret\n\t.section .fini_array,"aw",@fini_array\n\t.quad call_hook\n\t.section .rodata\nhook_mark:\t.ascii "."\nhook_name:\t.asciz "%s"\n' "$1"
}

# stopper: a function stop() that has hook() end a thread and wait for it, and
# then writes ".", which it can only while its library is mapped.
stopper() {
	printf '\t.text\n\t.globl stop\n\t.type stop,@function\nstop:\tsubq $8, %%rsp\n\tleaq stop_name(%%rip), %%rdi\n\tcall hook@PLT\n\taddq $8, %%rsp\n\tmovl $1, %%eax\n\tmovl $3, %%edi\n\tleaq stop_mark(%%rip), %%rsi\n\tmovl $1, %%edx\n\tsyscall\n\tret\n\t.section .rodata\nstop_mark:\t.ascii "."\nstop_name:\t.asciz "!"\n'
}

# finalizer: a __cxa_finalize(), which the loader calls for an object it unloads.
finalizer() {
	printf '\t.text\n\t.globl __cxa_finalize\n\t.type __cxa_finalize,@function\n__cxa_finalize:\tsubq $8, %%rsp\n\tleaq finalize_name(%%rip), %%rdi\n\tcall hook@PLT\n\taddq $8, %%rsp\n\tret\n\t.section .rodata\nfinalize_name:\t.asciz "%%"\n'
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

# one ANSWERS WRITTEN COMMANDS...: runs the commands under the loader in the
# program without a library.  ANSWERS is what the commands write, and WRITTEN
# what the constructors and destructors do.  A run that ends with a failure
# shows its status, and what the loader said, after the answers.
one() {
	answers=$1
	written=$2
	shift 2
	got=$(TEST_LIBRARY_PATH=$D timeout 60 "$WORK/startup" "$WORK/interpreter.so" "$WORK/empty" "$@" 2>"$WORK/err" 3>"$WORK/written")
	status=$?
	[ $status = 0 ] || got="$got (status $status)"
	[ ! -s "$WORK/err" ] || got="$got$(cat "$WORK/err")"
	result "$label" "$answers" "$got"
	result "$label, constructors and destructors" "$written" "$(cat "$WORK/written")"
}

# letters TEXT: its characters in order, to compare what ran and not when.
letters() {
	printf '%s' "$1" | fold -w 1 | LC_ALL=C sort | tr -d '\n'
}

# both ANSWERS WRITTEN COMMANDS...: the same, and then under the host's loader,
# whose constructors and destructors must be the same ones.  Their order is not
# compared: only the place of an object after what it needs is fixed.
both() {
	one "$@"
	[ $HOST = 1 ] || return 0
	shift 2
	got=$(LD_LIBRARY_PATH=$D timeout 60 "$WORK/empty-peer" "$@" 2>&1 3>"$WORK/written")
	status=$?
	[ $status = 0 ] || got="$got (status $status)"
	result "$label (host loader)" "$answers" "$got"
	result "$label, constructors and destructors (host loader)" "$(letters "$written")" "$(letters "$(cat "$WORK/written")")"
}

# The file that stands for the loader, and the entry of the programs.  Its
# functions jump to the addresses the test program writes in the words at its
# ELF entry: __tls_get_addr, hook, then dlsym.
printf '\t.text\n\t.globl __tls_get_addr\n\t.type __tls_get_addr,@function\n__tls_get_addr:\tjmp *slot(%%rip)\n\t.globl hook\n\t.type hook,@function\nhook:\tjmp *slot+8(%%rip)\n\t.globl dlsym\n\t.type dlsym,@function\ndlsym:\tjmp *slot+16(%%rip)\n\t.data\n\t.globl slot\n\t.hidden slot\nslot:\t.quad 0, 0, 0\n' | assemble interpreter
"$LD" -shared -Bsymbolic -e slot -soname ld.so -o "$WORK/interpreter.so" "$WORK/interpreter.o" || exit 1
printf '\t.text\n\t.globl _start\n_start:\tud2\n' | assemble entry

# s is a leaf.  p has a foo and needs s.  e reads a foo that it does not define
# and names no library for it; n reads a foo of its own.
{ :; } | library s
value 61 | library p "$D/libs.so"
getter | library e
{ value 2; getter; } | library n

# q needs a and b; a reads the foo of b without naming b.
getter | library a
value 62 | library b
{ :; } | library q "$D/liba.so" "$D/libb.so"

# A cycle: x needs y, and y needs x.  The destructor of each calls the other.
{ :; } | library x
{ printf '\t.text\n\t.globl in_y\n\t.type in_y,@function\nin_y:\tret\n'; caller fini in_x; } | library y "$D/libx.so"
{ printf '\t.text\n\t.globl in_x\n\t.type in_x,@function\nin_x:\tret\n'; caller fini in_y; } | library x "$D/liby.so"

# Thread-local: h defines foo, and t reads it without naming h.
thread_value 60 | library h
thread_getter | library t

# 7 has three pages of thread-local storage, and 8 has one.
{ thread_value 70; printf '\t.section .tbss,"awT",@nobits\n\t.zero 8192\n'; thread_getter; } | library 7
{ thread_value 80; thread_getter; } | library 8

# d needs s, and opens and closes it from its destructor; g opens and closes n,
# which nothing else uses.
closer libs.so | library d "$D/libs.so"
closer libn.so | library g

# u calls a function that nothing defines.  r needs p and u, and w needs h and u.
caller init nowhere | library u
{ :; } | library r "$D/libp.so" "$D/libu.so"
{ :; } | library w "$D/libh.so" "$D/libu.so"

# i is never unloaded once it is open (DF_1_NODELETE); j needs it and u.
{ :; } | library i -z nodelete
{ :; } | library j "$D/libi.so" "$D/libu.so"

# z's destructor closes the first library the program opened.
closer '~' | library z

# The destructor of 4 holds its own library, as one of a thread-local object
# registered from a destructor does.
closer '^' | library 4

# 9 lists the objects from its destructor.
closer ':' | library 9

# 5 has an exit handler that ends its thread and waits for it.  6 stands for the
# C library, whose __cxa_finalize() the loader calls.
stopper | library 5
finalizer | library 6

# f needs 1.  lib1.so.new is another file with the name of lib1.so, which writes
# 2; the commands hide, show, swap and unswap move these files about.
{ :; } | library 1
{ :; } | library f "$D/lib1.so"
{ :; } | library 2
"$LD" -shared -soname lib1.so -o "$D/lib1.so.new" "$WORK/lib2.o" || exit 1

# 3 needs thirty libraries, more than the room for them inside an object and
# more objects than the first chunk of the table holds, and reads a weak foo;
# the first of the thirty has a thread-local variable.
needed=
number=1
{ printf '\t.section .tdata,"awT",@progbits\n\t.globl bar\n\t.type bar,@tls_object\n\t.size bar,4\nbar:\t.long 7\n'; } | assemble nlocal
while [ $number -le 30 ]; do
	object=$WORK/entry.o
	[ $number != 1 ] || object=$WORK/nlocal.o
	"$LD" -shared -soname libn$number.so -o "$D/libn$number.so" "$object" || exit 1
	needed="$needed $D/libn$number.so"
	number=$((number + 1))
done
{ printf '\t.weak foo\n'; getter; } | assemble lib3
"$LD" -shared --allow-shlib-undefined -soname lib3.so -o "$D/lib3.so" "$WORK/lib3.o" $needed || exit 1

# ie reads its thread-local foo as only a module of startup can.
{ thread_value 1; printf '\t.text\n\t.globl get\n\t.type get,@function\nget:\tmovq foo@GOTTPOFF(%%rip), %%rax\n\tmovl %%fs:(%%rax), %%eax\n\tret\n'; } | assemble libie
"$LD" -shared -soname libie.so -o "$D/libie.so" "$WORK/libie.o" || exit 1

# hash has a SysV hash table of no buckets, text a relocation in its code, and
# top an empty load segment in place of its first header, at the top of the
# address space.
value 1 | assemble libhash
"$LD" -shared --hash-style=sysv -soname libhash.so -o "$D/libhash.so" "$WORK/libhash.o" || exit 1
offset=$(readelf -SW "$D/libhash.so" | sed -n 's/.* \.hash  *HASH  *[0-9a-f]*  *\([0-9a-f]*\) .*/\1/p')
printf '\0\0\0\0' | dd of="$D/libhash.so" bs=1 seek=$((0x$offset)) conv=notrunc 2>/dev/null || exit 1
printf '\t.text\n\t.globl code\ncode:\t.quad foo\n\t.data\n\t.globl foo\nfoo:\t.long 1\n' | assemble libtext
"$LD" -shared -z notext -soname libtext.so -o "$D/libtext.so" "$WORK/libtext.o" || exit 1
{ value 1; getter; } | assemble libtop
"$LD" -shared -soname libtop.so -o "$D/libtop.so" "$WORK/libtop.o" || exit 1
printf '\1\0\0\0\4\0\0\0\0\0\0\0\0\0\0\0\377\377\377\377\377\377\377\377\377\377\377\377\377\377\377\377\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\1\0\0\0\0\0\0\0' |
    dd of="$D/libtop.so" bs=1 seek=64 conv=notrunc 2>/dev/null || exit 1

# m needs s and a library whose file is not there; k needs s and c, whose file is
# not a library; l is cut short.
mkdir -p "$WORK/gone"
"$LD" -shared -soname libgone.so -o "$WORK/gone/libgone.so" "$WORK/entry.o" || exit 1
"$LD" -shared -soname libc.so -o "$WORK/gone/libc.so" "$WORK/entry.o" || exit 1
{ :; } | library m --no-as-needed "$D/libs.so" "$WORK/gone/libgone.so"
{ :; } | library k --no-as-needed "$D/libs.so" "$WORK/gone/libc.so"
echo "not a library" >"$D/libc.so"
dd if="$D/libn.so" of="$D/libl.so" bs=256 count=1 2>/dev/null || exit 1

# v reads the foo of version V1 from o, which has only V2 when it is loaded.
echo 'V1 { global: foo; };' >"$WORK/v1.map"
echo 'V2 { global: foo; };' >"$WORK/v2.map"
value 1 | assemble versioned
"$LD" -shared -soname libo.so --version-script="$WORK/v1.map" -o "$WORK/gone/libo.so" "$WORK/versioned.o" || exit 1
getter | library v "$WORK/gone/libo.so"
"$LD" -shared -soname libo.so --version-script="$WORK/v2.map" -o "$D/libo.so" "$WORK/versioned.o" || exit 1

program empty

# A library stays while a reference is bound to it.
label="a reference to a global library"
both "open open closed 61" speEPS "O$D/libp.so" "o$D/libe.so" c0 g1
label="a reference to a global library, both closed"
both "open open closed closed " speEPS "O$D/libp.so" "o$D/libe.so" c0 c1 list

# One object has one handle, which is closed once for each opening.
label="an object opened twice has one handle"
both "open open open same other closed 61 closed not-closed" speEPS "O$D/libp.so" "o$D/libp.so" "o$D/libe.so" q01 q02 c0 f1 c1 c0
label="a library kept by a reference stays in the global scope"
both "open open closed 61" speEPS "O$D/libp.so" "o$D/libe.so" c0 d
label="a library kept by a reference is opened again"
both "open open closed open closed 61" speEPS "O$D/libp.so" "o$D/libe.so" c0 "o$D/libp.so" c2 g1
label="a reference inside the group of one dlopen()"
both "open open closed 62" abqQBA "o$D/libq.so" "o$D/liba.so" c0 g1
label="a reference inside the group, both closed"
both "open open closed closed " abqQBA "o$D/libq.so" "o$D/liba.so" c0 c1 list
label="a thread-local reference to a global library"
both "open open closed 60" htTH "O$D/libh.so" "o$D/libt.so" c0 g1
label="no reference is bound"
both "open open closed b" spbPSB "O$D/libp.so" "o$D/libb.so" c0 list

# A cycle goes when nothing outside it uses it, after every destructor in it ran.
label="a cycle, closed"
both "open closed " yxXY "o$D/libx.so" c0 list
label="a cycle, closed and opened again"
both "open closed open yx" yxXYxyYX "o$D/libx.so" c0 "o$D/liby.so" list
label="a cycle, one of the two still open"
both "open open closed xy" yxXY "o$D/libx.so" "o$D/liby.so" c0 list
label="a cycle, both closed"
both "open open closed closed " yxXY "o$D/libx.so" "o$D/liby.so" c0 c1 list

# A destructor may open and close a library.  One that nothing else uses goes
# after that destructor has returned.
label="a destructor that opens and closes what its library needs"
both "open +closed " sdD.S "o$D/libd.so" c0 list
label="a destructor that opens and closes another library"
both "open +closed " gGn.N "o$D/libg.so" c0 list

# A destructor that exit() runs may close its own library, which stays mapped.
label="a destructor at exit closes its own library"
one "$(printf 'open\n+')" zZ. "o$D/libz.so"

# A cycle that goes leaves nothing behind, however often it is opened.
cycles=
round=0
while [ $round -lt 21 ]; do
	cycles="${cycles}yxXY"
	round=$((round + 1))
done
label="a cycle opened and closed over and over"
one "open closed changed cycled same" "$cycles" "o$D/libx.so" c0 m "k$D/libx.so" m

# A hold keeps a library mapped after its last handle, as a destructor of a
# thread-local object that has not run keeps it.  The library goes with the next
# dlclose() after the release, not with the release.
label="a held library stays after dlclose() and after its release"
one "open held closed ps dropped ps" spPS "o$D/libp.so" h0 c0 list u0 list
label="a released library goes with the next dlclose() of another"
one "open held closed dropped open psn closed " spnNPS "o$D/libp.so" h0 c0 u0 "o$D/libn.so" list c1 list
label="a held library stays at the dlclose() of another"
one "open held closed open closed ps" spnNPS "o$D/libp.so" h0 c0 "o$D/libn.so" c1 list
label="two holds release one after the other"
one "open held held closed dropped open closed ps dropped open closed " spnNnNPS "o$D/libp.so" h0 h0 c0 u0 \
    "o$D/libn.so" c1 list u1 "o$D/libn.so" c2 list
label="a held library is opened again and closed again"
one "open held closed open closed ps dropped open closed " spPS "o$D/libp.so" h0 c0 "o$D/libp.so" c1 list u0 \
    "o$D/libp.so" c2 list
label="a hold released while the handle is open"
one "open held dropped ps closed " spPS "o$D/libp.so" h0 u0 list c0 list
label="a hold keeps what the library is bound to"
one "open open held closed closed pse dropped open closed " speEPS "O$D/libp.so" "o$D/libe.so" h1 c0 c1 list u0 \
    "o$D/libe.so" c2 list
label="a library that is never unloaded needs no hold"
one "open none closed i" iI "o$D/libi.so" h0 c0 list
label="a hold that exit() finds is left"
one "open held closed" spPS "o$D/libp.so" h0 c0
label="a hold releases nothing of another error"
one "open none held dropped undefined symbol: nowhere needed by \"$D/libu.so\"" spPS "o$D/libp.so" "o$D/libu.so" h0 u0 e
label="a destructor that holds its own library"
one "open +closed 4 dropped 4 open closed " 44.nN "o$D/lib4.so" c0 list u0 list "o$D/libn.so" c1 list

# The exit handler of a library may wait for a thread that has the last hold of
# it: the library must be there when the wait ends, and the thread that releases
# the hold must not be the one that runs the handler.
label="an exit handler that waits for the thread with the last hold"
one "open open stop held closed 65 +exited 65" 65.56 "O$D/lib6.so" "o$D/lib5.so" s1 h1 c1 list x list
label="a thread with the last hold that ends after dlclose()"
one "open open stop held closed ended 65 open +closed 6" 65.56 "O$D/lib6.so" "o$D/lib5.so" s1 h1 c1 w list "o$D/lib5.so" c2 list

# What a loaded library needs is looked for once: a later dlopen() neither fails
# because that file has gone, nor maps another one put at its name.
label="a needed library whose file has gone"
both "open done open f1b done" 1fbBF1 "o$D/libf.so" hide "o$D/libb.so" list show
label="another file put at the name of a needed library"
both "open done open f1b done" 1fbBF1 "o$D/libf.so" swap "o$D/libb.so" list unswap

# A thread-local variable asked for by name is the calling thread's copy, with
# and without a use by the library before.
label="dlsym() of a thread-local variable"
both "open 80 80" 88 "o$D/lib8.so" f0 g0
both "open 80 80" 88 "o$D/lib8.so" g0 f0

# RTLD_NOLOAD finds a loaded library under every path that leads to its file.
# The relative paths are taken from the directory of the libraries.
ln -s libp.so "$D/alias.so" || exit 1
cd "$D" || exit 1
label="RTLD_NOLOAD with the relative path that opened the library"
both "open open 61" spPS o./libp.so n./libp.so f1
label="RTLD_NOLOAD with other paths of the file"
both "open open 61 open 61" spPS "o$D/libp.so" n./libp.so f1 n../objects/libp.so f2
label="RTLD_NOLOAD through a link"
both "open open 61 open 61" spPS "o$D/libp.so" n./alias.so f1 nalias.so f2
label="RTLD_NOLOAD for a library opened through a link"
both "open open 61 open 61" spPS "o$D/alias.so" "n$D/libp.so" f1 nlibp.so f2
label="the handle of RTLD_NOLOAD keeps the library"
both "open open closed 61 closed " spPS o./libp.so n./libp.so c0 f1 c1 list
label="RTLD_NOLOAD after the last dlclose()"
both "open closed none" spPS o./libp.so c0 n./libp.so
label="RTLD_NOLOAD for a held library"
one "open held closed open 61 closed ps" spPS o./libp.so h0 c0 n./libp.so f1 c1 list
label="RTLD_NOLOAD for a library whose file has gone"
both "open done open none done" 11 "o$D/lib1.so" hide "n$D/lib1.so" n./lib1.so show
label="RTLD_NOLOAD with another file at the path"
both "open done none open done" 11 "o$D/lib1.so" swap n./lib1.so "n$D/lib1.so" unswap
label="RTLD_NOLOAD for a library that is not loaded"
one "none shared object not loaded none shared object not loaded" "" n./libp.so e nnot-there.so e
label="RTLD_NOLOAD maps nothing and keeps no file open"
one "none changed none none same" "" n./libp.so m n./libp.so n./libp.so m
rounds=
answers=
round=1
while [ $round -le 40 ]; do
	rounds="$rounds n./libp.so"
	answers="${answers}none "
	round=$((round + 1))
done
got=$(ulimit -n 16; TEST_LIBRARY_PATH=$D timeout 60 "$WORK/startup" "$WORK/interpreter.so" "$WORK/empty" \
    $rounds o./libp.so 2>&1 3>/dev/null)
result "$label, forty times" "${answers}open" "$got"
cd "$ROOT" || exit 1

# A dlopen() that fails returns NULL and leaves nothing behind.
label="an undefined symbol"
both "none " "" "o$D/libu.so" list
label="an undefined symbol in a needed library"
both "none " "" "o$D/libr.so" list
label="an undefined symbol, what was open before stays"
both "open none ps 61" spPS "o$D/libp.so" "o$D/libr.so" list f0
label="an undefined symbol, opened as global"
both "none none" "" "O$D/libr.so" d
label="an undefined symbol, then a global library"
both "none open 61" spPS "O$D/libr.so" "O$D/libp.so" d
label="an undefined symbol, then the needed library alone"
both "none open 61 closed " spPS "o$D/libr.so" "o$D/libp.so" f1 c1 list
label="an undefined symbol that a later global library defines"
both "none open open 61" speEPS "o$D/libe.so" "O$D/libp.so" "o$D/libe.so" g2
label="an undefined symbol beside a thread-local library"
both "none open open 60" htTH "o$D/libw.so" "O$D/libh.so" "o$D/libt.so" g2
label="an undefined symbol beside a library that is never unloaded"
both "none " "" "o$D/libj.so" list
label="a needed library that is not there"
both "none " "" "o$D/libm.so" list
label="a needed file that is not a library"
both "none " "" "o$D/libk.so" list
label="a file cut short"
both "none " "" "o$D/libl.so" list
label="a library is listed while its destructors run, and not after"
both "open 9closed " "99." "o$D/lib9.so" c0 list
label="a version that is not there"
both "none " "" "o$D/libv.so" list
label="a program goes on after many failures"
both "none none none open 2" nN "o$D/libu.so" "o$D/libm.so" "o$D/libk.so" "o$D/libn.so" g3

# The host's loader words its messages otherwise, so these are not compared.
label="dlerror names the symbol and the object, once"
one "none undefined symbol: nowhere needed by \"$D/libu.so\" -" "" "o$D/libu.so" e e
label="dlerror names the library that is not there"
one "none cannot open dependency \"libgone.so\" needed by \"$D/libm.so\"" "" "o$D/libm.so" e
label="failed dlopen() calls leave no mapping behind"
one "none changed none same" "" "o$D/libu.so" m "k$D/libu.so" m
label="failed dlopen() calls of each kind leave no mapping behind"
one "none none none none changed none none none none same" "" \
    "o$D/libr.so" "o$D/libm.so" "o$D/libk.so" "o$D/libw.so" m \
    "k$D/libr.so" "k$D/libm.so" "k$D/libk.so" "k$D/libw.so" m

# The loader refuses these, which the host's loader may not.
label="a thread-local reference that needs the static area"
one "none" "" "o$D/libie.so"
label="a hash table that cannot be"
one "none" "" "o$D/libhash.so"
label="relocations in the code"
one "none" "" "o$D/libtext.so"

# An empty segment maps nothing and is passed over, so the library opens, where
# the host's loader refuses the file; what matters is that the loader does not
# end the process on it, and that no address is taken from the empty segment.
label="an empty load segment at the top of the address space"
one "open 1 elf closed " "" "o$D/libtop.so" g0 b0 c0 list

# The end of a thread frees all of its thread-local storage and no more, also
# when another thread replaces the library meanwhile by one with a smaller or a
# larger block, which gets the number of the first one's module.
label="a thread ends while its library is replaced by a smaller one"
one "open whole 8" 7788 "o$D/lib7.so" "t0$D/lib8.so" list
label="a thread ends while its library is replaced by a larger one"
one "open whole 7" 8877 "o$D/lib8.so" "t0$D/lib7.so" list

# Every mmap of a load fails once: the dlopen() either fails or succeeds, the
# next one succeeds, and nothing is left of the failed one.
label="each mmap of a load fails once"
loaded=ps3$(printf 'n%.0s' $(seq 30))
bad=
failures=0
round=1
while [ $round -le 40 ]; do
	got=$(TEST_LIBRARY_PATH=$D timeout 60 "$WORK/startup" "$WORK/interpreter.so" "$WORK/empty" \
	    "O$D/libp.so" "F$round" "o$D/lib3.so" "o$D/lib3.so" g2 list 2>&1 3>"$WORK/written")
	status=$?
	case "$status $got" in
	"0 open set none open 61 $loaded") failures=$((failures + 1)) ;;
	"0 open set open open 61 $loaded") ;;
	*) bad="$bad F$round: $status $got;" ;;
	esac
	[ "$(cat "$WORK/written")" = spPS ] || bad="$bad F$round wrote $(cat "$WORK/written");"
	round=$((round + 1))
done
result "$label" "" "$bad"
result "$label, some dlopen() failed" yes "$([ $failures -gt 0 ] && echo yes)"

# A failed load closes what it opened: after forty of them in one process with
# few descriptors, a library still opens.
label="failed loads keep no file open"
rounds=
answers=
round=1
while [ $round -le 40 ]; do
	rounds="$rounds F$round o$D/lib3.so"
	answers="${answers}set none "
	round=$((round + 1))
done
got=$(ulimit -n 16; TEST_LIBRARY_PATH=$D timeout 60 "$WORK/startup" "$WORK/interpreter.so" "$WORK/empty" \
    $rounds "o$D/libb.so" 2>&1 3>/dev/null)
result "$label" "${answers}open" "$got"

# At the start of a program an undefined symbol still ends the process.
"$LD" -pie --dynamic-linker /lib/ld.so --export-dynamic --allow-shlib-undefined \
    -o "$WORK/broken" "$WORK/entry.o" "$D/libu.so" || exit 1
got=$(TEST_LIBRARY_PATH=$D timeout 60 "$WORK/startup" "$WORK/interpreter.so" "$WORK/broken" list 2>&1 3>"$WORK/written")
result "an undefined symbol at the start" 127 $?
result "an undefined symbol at the start, its name" yes "$(printf '%s' "$got" | grep -q 'nowhere' && echo yes)"
result "an undefined symbol at the start, no constructor" "" "$(cat "$WORK/written")"

echo "$COUNT checks, $FAILED failed"
[ "$FAILED" -eq 0 ] || exit 1
exit 0
