#!/bin/sh
# Host test of the symbol versions in the run-time loader.
#
#   sh tests/rtld-symbol-version-host-test.sh [WORKDIR]
#
# Builds tests/rtld-symbol-version-host-test.c, which contains the lookup of
# src/rtld/rtld.c from $TREE (default: this tree), links small x86_64 objects
# with and without symbol versions, and checks which definition each reference
# binds to.  Every definition of "foo" holds a number of its own, so the number
# tells the definition.  The objects are linked with each linker of $LDS
# (default: "ld.lld ld") and with each of the two kinds of hash table.
#
# On an x86_64 Linux host the same files are also run under the host's loader,
# which must give the same number.  Needs clang, the linkers and
# /usr/bin/python3; nothing is removed.  Without a WORKDIR a new directory is
# made under build/tmp, and its path is printed.
#
# ZLD, when it names the tree's own linker built for the host, links the
# libraries whose versions come from a script alone with it as well.
#
# Prints PASS or FAIL per check and exits 1 if one failed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
CC=${CC:-clang}
LDS=${LDS:-"ld.lld ld"}
ZLD=${ZLD:-}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/rtld-symbol-version.XXXXXX")}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
echo "work directory: $WORK"
TMPDIR=$WORK
export TMPDIR

FAILED=0
COUNT=0
LOADER=/lib64/ld-linux-x86-64.so.2
HOST=0
if [ "$(uname -sm)" = "Linux x86_64" ] && [ -x "$LOADER" ]; then
	HOST=1
fi

# Builds the program that holds the loader's lookup.
FLAGS="-std=gnu11 -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 -DKERN_UAPI_NATIVE
    -nostdinc -I$TREE -I$TREE/include/libc -I$TREE/include -I$TREE/src
    -ffreestanding -fno-builtin -fno-stack-protector -mgeneral-regs-only
    -O1 -g -Wall -Wextra -Werror"
QUERY=$WORK/query
{ $CC $FLAGS -c "$ROOT/tests/rtld-symbol-version-host-test.c" -o "$WORK/query.o" &&
    $CC $FLAGS -c "$TREE/src/rtld/string.c" -o "$WORK/string.o" &&
    $CC "$WORK/query.o" "$WORK/string.o" -o "$QUERY"; } >"$WORK/build.log" 2>&1 || {
	echo "BUILD FAILED"
	cat "$WORK/build.log"
	exit 1
}

# value LABEL NUMBER: a global integer.
value() {
	printf '\t.data\n\t.globl %s\n\t.type %s,@object\n\t.size %s,4\n%s:\t.long %s\n' \
	    "$1" "$1" "$1" "$1" "$2"
}

# thread_value LABEL NUMBER: a global thread-local integer.
thread_value() {
	printf '\t.section .tdata,"awT",@progbits\n\t.globl %s\n\t.type %s,@tls_object\n\t.size %s,4\n%s:\t.long %s\n' \
	    "$1" "$1" "$1" "$1" "$2"
}

# getter FUNCTION LABEL: a function that returns the integer a GOT slot reaches.
getter() {
	printf '\t.text\n\t.globl %s\n\t.type %s,@function\n%s:\tmovq %s@GOTPCREL(%%rip), %%rax\n\tmovl (%%rax), %%eax\n\tret\n' \
	    "$1" "$1" "$1" "$2"
}

# start FUNCTION: a program that exits with what the function returns.
start() {
	printf '\t.text\n\t.globl _start\n_start:\tcall %s@PLT\n\tmovl %%eax, %%edi\n\tmovl $60, %%eax\n\tsyscall\n' "$1"
}

# assemble NAME: makes NAME.o from the source on the standard input.
assemble() {
	{
		cat
		printf '\t.section .note.GNU-stack,"",@progbits\n'
	} >"$WORK/$1.s"
	$CC -c "$WORK/$1.s" -o "$WORK/$1.o" || exit 1
}

# A library with one foo, and one with a foo of each of two versions.
{ value foo 1; getter get foo; } | assemble one
{
	value foo_1 1
	value foo_2 2
	printf '\t.symver foo_1,foo@V1,remove\n\t.symver foo_2,foo@@V2,remove\n'
	getter get foo_1
	getter get2 foo_2
} | assemble two

# A library with a protected foo, whose own reference stays inside.
{ value foo 1; printf '\t.protected foo\n'; getter get foo; } | assemble protected

# Objects for LD_PRELOAD; the last has a foo without a version and a foo@V1.
{ value foo 50; value bar 0; } | assemble pre
{
	value foo 54
	value foo_1 55
	value bar 0
	printf '\t.symver foo_1,foo@V1,remove\n'
} | assemble mixed

# Programs: one asks get, one asks get2, one reads foo itself.
start get | assemble start
start get2 | assemble start2
{ printf '\t.data\nhere:\t.long 0\n'; getter read_foo foo; start read_foo; } | assemble reader
value foo 100 | assemble own

# The thread-local forms: a library, a program's own variable, a start.
{
	thread_value foo 1
	printf '\t.text\n\t.globl get\nget:\t.byte 0x66\n\tleaq foo@tlsgd(%%rip), %%rdi\n\t.word 0x6666\n\trex64\n\tcall __tls_get_addr@PLT\n\tmovl (%%rax), %%eax\n\tret\n'
} | assemble thread
thread_value foo 100 | assemble thread_own

echo 'V1 { global: foo; };' >"$WORK/v1.map"
echo 'V1 { global: foo; get; };' >"$WORK/v1get.map"
echo 'V1 { global: foo; get; }; V2 { global: foo; get2; } V1;' >"$WORK/v12.map"
echo 'V2 { global: foo; };' >"$WORK/v2.map"
echo 'V9 { global: bar; };' >"$WORK/v9.map"
echo 'V1 { }; V9 { global: bar; };' >"$WORK/v19.map"
echo 'V1 { global: get; local: foo; };' >"$WORK/local.map"

# result NAME WANTED GOT: one line of the report.
result() {
	COUNT=$((COUNT + 1))
	if [ "$2" = "$3" ]; then
		echo "PASS: $1"
	else
		echo "FAIL: $1: wanted $2, got $3"
		FAILED=$((FAILED + 1))
	fi
}

# set_index LIBRARY OUTPUT INDEX: a copy of a library whose foo has another index
# in the table of versions.
cat >"$WORK/set-index.py" <<'PYEOF'
import struct
import sys

data = bytearray(open(sys.argv[1], "rb").read())
start, = struct.unpack_from("<Q", data, 0x28)
count, = struct.unpack_from("<H", data, 0x3c)
sections = [struct.unpack_from("<IIQQQQIIQQ", data, start + 64 * i) for i in range(count)]
symbols = next(s for s in sections if s[1] == 11)
versions = next(s for s in sections if s[1] == 0x6fffffff)
strings = sections[symbols[6]][4]
found = 0
for i in range(symbols[5] // 24):
    name, = struct.unpack_from("<I", data, symbols[4] + 24 * i)
    end = data.index(0, strings + name)
    if data[strings + name:end] == b"foo":
        struct.pack_into("<H", data, versions[4] + 2 * i, int(sys.argv[3], 0))
        found += 1
if found != 1:
    sys.exit("foo was found %d times" % found)
open(sys.argv[2], "wb").write(data)
PYEOF
set_index() {
	/usr/bin/python3 -I "$WORK/set-index.py" "$D/$1" "$D/$2" "$3" || exit 1
}

# bind NAME WANTED FROM REFERENCE PROGRAM PRELOAD LIBRARY: what a reference binds
# to.  FROM is 0 for one the program makes and 1 for the library.  PRELOAD may be
# "-".  A WANTED of "undefined" is an undefined symbol, and one of "local" a
# reference that needs no relocation.
bind() {
	name="$SET: $1"
	wanted=$2
	object=$3
	reference=$4
	program=$5
	preload=$6
	library=$7
	files=$D/$library
	if [ "$preload" != - ]; then
		files="$D/$preload $files"
		[ "$object" = 0 ] || object=2
	fi
	got=$("$QUERY" ref "$object" "$reference" "$D/$program" $files 2>"$WORK/query.err")
	if grep -q 'undefined symbol' "$WORK/query.err"; then
		got=undefined
	fi
	result "$name" "$wanted" "$got"

	# The same files under the host's loader; it refuses some with a text of its own.
	[ $HOST = 1 ] && [ "$wanted" != undefined ] || return 0
	[ "$wanted" != local ] || wanted=1
	run=$D/run$COUNT
	mkdir -p "$run"
	cp "$D/$library" "$run/lib.so"
	if [ "$preload" = - ]; then
		LD_LIBRARY_PATH=$run "$D/$program" 2>"$run/err"
	else
		LD_LIBRARY_PATH=$run LD_PRELOAD=$D/$preload "$D/$program" 2>"$run/err"
	fi
	result "$name (host loader)" "$wanted" $?
}

# opened NAME WANTED OBJECT REFERENCE FILES...: the same with a "+" in the
# files, before those that dlopen() brings in.
opened() {
	name="$SET: $1"
	wanted=$2
	object=$3
	reference=$4
	shift 4
	got=$(cd "$D" && "$QUERY" ref "$object" "$reference" "$@" 2>"$WORK/query.err")
	if grep -q 'undefined symbol' "$WORK/query.err"; then
		got=undefined
	fi
	result "$name" "$wanted" "$got"
}

# asked NAME WANTED SYMBOL FILE: what a request for a symbol finds in one object.
asked() {
	got=$(cd "$D" && "$QUERY" sym 1 "$3" program "$4" 2>&1)
	result "$SET: $1" "$2" "$got"
}

# shared LINKER OUTPUT ARGUMENTS...: a library, which the programs call lib.so,
# or an object to preload, which needs a name of its own.
shared() {
	linker=$1
	output=$2
	shift 2
	soname=lib.so
	case $output in
	pre*|mixed*)
		soname=$output
		;;
	esac
	"$linker" -shared -soname "$soname" -o "$D/$output" "$@" || exit 1
}

# program OUTPUT OBJECTS... LIBRARY: a program that exports its names.
program() {
	output=$1
	shift
	"$LD" --hash-style="$STYLE" -pie --dynamic-linker "$LOADER" --export-dynamic \
	    --allow-shlib-undefined -o "$D/$output" "$@" || exit 1
}

# The checks a library with one foo@@V1 takes part in; $1 is its file name.
one_version() {
	bind "$1, alone" 1 1 foo@V1 program - "$1"
	bind "$1, a program without versions defines foo" 100 1 foo@V1 program_own - "$1"
	bind "$1, a preloaded foo without versions" 50 1 foo@V1 program pre.so "$1"
	bind "$1, a preloaded foo of the same version" 50 1 foo@V1 program pre_v1.so "$1"
	bind "$1, a preloaded foo of another version" 1 1 foo@V1 program pre_v2.so "$1"
	bind "$1, a preloaded foo without a version among versions" 50 1 foo@V1 program pre_v9.so "$1"
	bind "$1, a preloaded foo and foo@V1" 55 1 foo@V1 program mixed.so "$1"
	bind "$1, a program refers to foo@V1" 1 0 foo@V1 reader - "$1"
	bind "$1, a program refers to foo@V1, foo is preloaded" 50 0 foo@V1 reader pre.so "$1"
	opened "$1, opened" 1 1 foo@V1 program + "$1"
	opened "$1, opened, the program defines foo" 100 1 foo@V1 program_own + "$1"
	opened "$1, opened, foo is preloaded" 50 2 foo@V1 program pre.so + "$1"
	opened "$1, opened after a foo without versions" 1 2 foo@V1 program + pre.so "$1"
	opened "$1, opened after a foo without a version among versions" 1 2 foo@V1 program + pre_v9.so "$1"
	asked "$1, dlsym" 1 foo "$1"
	asked "$1, dlvsym V1" 1 foo@V1 "$1"
	asked "$1, dlvsym V2" none foo@V2 "$1"
}

# Links the objects with every linker and hash table, and checks them.
for LD in $LDS; do
	for STYLE in sysv gnu; do
		SET="$(basename -- "$LD") $STYLE"
		D=$WORK/$(basename -- "$LD")-$STYLE
		mkdir -p "$D"
		H=--hash-style=$STYLE

		# The libraries, then the preloaded objects, then the programs.
		shared "$LD" one.so $H --version-script="$WORK/v1.map" "$WORK/one.o"
		shared "$LD" one_get.so $H --version-script="$WORK/v1get.map" "$WORK/one.o"
		shared "$LD" two.so $H --version-script="$WORK/v12.map" "$WORK/two.o"
		shared "$LD" plain.so $H "$WORK/one.o"
		shared "$LD" symbolic.so $H -Bsymbolic --version-script="$WORK/v1.map" "$WORK/one.o"
		shared "$LD" protected.so $H --version-script="$WORK/v1.map" "$WORK/protected.o"
		shared "$LD" local.so $H --version-script="$WORK/local.map" "$WORK/one.o"
		shared "$LD" other.so $H --version-script="$WORK/v2.map" "$WORK/one.o"
		shared "$LD" thread.so $H --version-script="$WORK/v1.map" "$WORK/thread.o"
		shared "$LD" pre.so $H "$WORK/pre.o"
		shared "$LD" pre_v1.so $H --version-script="$WORK/v1.map" "$WORK/pre.o"
		shared "$LD" pre_v2.so $H --version-script="$WORK/v2.map" "$WORK/pre.o"
		shared "$LD" pre_v9.so $H --version-script="$WORK/v9.map" "$WORK/pre.o"
		shared "$LD" mixed.so $H --version-script="$WORK/v19.map" "$WORK/mixed.o"
		program program "$WORK/start.o" "$D/one.so"
		program program_own "$WORK/start.o" "$WORK/own.o" "$D/one.so"
		program program_versions "$WORK/start.o" "$WORK/own.o" "$D/one_get.so"
		program reader "$WORK/reader.o" "$D/one.so"
		program first "$WORK/start.o" "$D/two.so"
		program second "$WORK/start2.o" "$D/two.so"
		program first_own "$WORK/start.o" "$WORK/own.o" "$D/two.so"
		program second_own "$WORK/start2.o" "$WORK/own.o" "$D/two.so"
		program thread_own "$WORK/start.o" "$WORK/thread_own.o" "$D/thread.so"

		one_version one.so

		# The program's own foo has no version, but the program refers to others.
		bind "the program defines foo and has versions" 100 1 foo@V1 program_versions - one_get.so

		# Without a version: the index 0 or 1, and not marked as hidden.
		set_index pre_v9.so pre_index0.so 0
		set_index pre_v9.so pre_index1.so 1
		set_index pre_v9.so pre_hidden0.so 0x8000
		set_index pre_v9.so pre_hidden1.so 0x8001
		bind "a preloaded foo of index 0" 50 1 foo@V1 program pre_index0.so one.so
		bind "a preloaded foo of index 1" 50 1 foo@V1 program pre_index1.so one.so
		bind "a preloaded foo of index 0, hidden" 1 1 foo@V1 program pre_hidden0.so one.so
		bind "a preloaded foo of index 1, hidden" 1 1 foo@V1 program pre_hidden1.so one.so

		# Two versions in one library.
		bind "two versions, foo@V1" 1 1 foo@V1 first - two.so
		bind "two versions, foo@@V2" 2 1 foo@V2 second - two.so
		bind "two versions, foo@V1, the program defines foo" 100 1 foo@V1 first_own - two.so
		bind "two versions, foo@@V2, the program defines foo" 100 1 foo@V2 second_own - two.so
		bind "two versions, foo@V1, V1 is preloaded" 50 1 foo@V1 first pre_v1.so two.so
		bind "two versions, foo@@V2, V1 is preloaded" 2 1 foo@V2 second pre_v1.so two.so
		bind "two versions, foo@V1, V2 is preloaded" 1 1 foo@V1 first pre_v2.so two.so
		bind "two versions, foo@@V2, V2 is preloaded" 50 1 foo@V2 second pre_v2.so two.so
		bind "two versions, foo@@V2, foo and foo@V1 are preloaded" 54 1 foo@V2 second mixed.so two.so
		asked "two versions, dlsym" 2 foo two.so
		asked "two versions, dlvsym V1" 1 foo@V1 two.so
		asked "two versions, dlvsym V2" 2 foo@V2 two.so
		asked "foo and foo@V1, dlsym" 54 foo mixed.so
		asked "foo and foo@V1, dlvsym V1" 55 foo@V1 mixed.so
		asked "foo and foo@V1, dlvsym V2" none foo@V2 mixed.so
		asked "no versions, dlsym" 1 foo plain.so
		asked "no versions, dlvsym V1" 1 foo@V1 plain.so
		asked "a foo without a version among versions, dlvsym V1" none foo@V1 pre_v9.so

		# References that the linker kept inside the library.
		bind "-Bsymbolic" local 1 foo program_own - symbolic.so
		bind "protected" local 1 foo program_own - protected.so
		bind "a local name" local 1 foo program_own - local.so

		# No versions at all: the program's definition comes first.
		bind "no versions, the program defines foo" 100 1 foo program_own - plain.so
		bind "no versions, foo is preloaded" 50 1 foo program pre.so plain.so

		# The program was linked with a library that had versions.
		bind "the library has lost its versions" 1 0 foo@V1 reader - plain.so
		bind "the library has another version" undefined 0 foo@V1 reader - other.so

		# Thread-local variables are bound by a function of their own.
		opened "thread-local" 1 1 foo@V1 program thread.so
		opened "thread-local, the program defines foo" 100 1 foo@V1 thread_own thread.so
		opened "thread-local, foo is preloaded" 100 2 foo@V1 program thread_own thread.so
		opened "thread-local, opened after a foo without versions" 1 2 foo@V1 program + thread_own thread.so
	done
done

# The libraries that need only a script, linked with the tree's linker.
if [ -n "$ZLD" ]; then
	shared "$ZLD" tree_one.so --version-script="$WORK/v1.map" "$WORK/one.o"
	shared "$ZLD" pre.so "$WORK/pre.o"
	shared "$ZLD" pre_v1.so --version-script="$WORK/v1.map" "$WORK/pre.o"
	shared "$ZLD" pre_v2.so --version-script="$WORK/v2.map" "$WORK/pre.o"
	shared "$ZLD" pre_v9.so --version-script="$WORK/v9.map" "$WORK/pre.o"
	SET="the tree's linker"
	one_version tree_one.so
fi

echo "$COUNT checks, $FAILED failed"
[ "$FAILED" -eq 0 ] || exit 1
exit 0
