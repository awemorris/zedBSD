#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Checks the c17 utility (and, when given, c99) against cases written from
# the POSIX.1-2024 c17 page: OPTIONS, OPERANDS, STDOUT, EXIT STATUS,
# CONSEQUENCES OF ERRORS and the Standard Libraries of the EXTENDED
# DESCRIPTION.  Each case makes small files in its own directory, runs the
# utility and checks its exit status, its output and the files it made.
# The last line is "xcu-c17: PASS <n>" or "xcu-c17: FAIL <cases>".
#
# usage: sh xcu-c17.sh --c17 PATH [--c99 PATH] [--run RUNNER] [--elfdump PATH]
#                      [--ar PATH] [--work DIR] [--getconf PATH]
#
#   --c17 PATH     the c17 utility under test (/usr/bin/c17 on zedBSD).
#   --c99 PATH     also checks the cases the c99 page shares with c17; their
#                  summary is the line "xcu-c99: PASS <n>" or "FAIL <cases>"
#                  before the last line.
#   --run RUNNER   runs each program made by a case as "sh RUNNER x86_64
#                  PROGRAM" (a cross check on another machine); without it
#                  the programs run here.
#   --elfdump PATH the ELF dump of the tests (tests/elfdump.c), for the
#                  cases that look into the files made; without it those
#                  cases fail with "no elfdump".
#   --ar PATH      the archiver for the .a files (default ar).
#   --getconf PATH the getconf utility of this machine, for the case of the
#                  c17 page EXAMPLES 2 (case 16; without it the case is
#                  not run).  It runs here, not through --run.
#   --work DIR     the work directory, which must not exist (default a new
#                  directory under ${TMPDIR:-/tmp}); it is left in place.
#
# ZCC_C17_FLAGS holds words put before the other arguments of every call of
# the utility (a cross check gives "--sysroot=DIR" there).
#

set -u

usage() {
	echo "usage: sh xcu-c17.sh --c17 PATH [--c99 PATH] [--run RUNNER] [--elfdump PATH] [--ar PATH] [--work DIR] [--getconf PATH]" >&2
	exit 2
}

# Refuses a call without arguments with the usage line.
if [ $# -eq 0 ]; then
	usage
fi

c17=
c99=
runner=
elfdump=
archiver=ar
work=
getconf=
while [ $# -gt 0 ]; do
	case $1 in
	--c17) [ $# -ge 2 ] || usage; c17=$2; shift 2 ;;
	--c99) [ $# -ge 2 ] || usage; c99=$2; shift 2 ;;
	--run) [ $# -ge 2 ] || usage; runner=$2; shift 2 ;;
	--elfdump) [ $# -ge 2 ] || usage; elfdump=$2; shift 2 ;;
	--ar) [ $# -ge 2 ] || usage; archiver=$2; shift 2 ;;
	--getconf) [ $# -ge 2 ] || usage; getconf=$2; shift 2 ;;
	--work) [ $# -ge 2 ] || usage; work=$2; shift 2 ;;
	*) usage ;;
	esac
done
[ -n "$c17" ] || usage
[ -x "$c17" ] || { echo "xcu-c17: $c17 is not an executable file" >&2; exit 2; }
[ -z "$c99" ] || [ -x "$c99" ] || { echo "xcu-c17: $c99 is not an executable file" >&2; exit 2; }
[ -z "$getconf" ] || [ -x "$getconf" ] || { echo "xcu-c17: $getconf is not an executable file" >&2; exit 2; }

# The work directory: new, so that no file of an earlier run is taken for a result.
if [ -z "$work" ]; then
	work=$(mktemp -d "${TMPDIR:-/tmp}/xcu-c17.XXXXXX") || exit 2
elif [ -e "$work" ]; then
	echo "xcu-c17: $work exists" >&2
	exit 2
else
	mkdir -p "$work" || exit 2
fi
work=$(cd "$work" && pwd)
flags=${ZCC_C17_FLAGS:-}

# The utility of the case being run (c17 or c99) and the case's own directory.
utility=$c17
case_dir=

# Runs the utility in the case's directory with the common words first; the
# standard error goes to the file err of the directory.
u() {
	(cd "$case_dir" && timeout 120 "$utility" $flags "$@") 2> "$case_dir/err"
}

# Runs a program made by a case and writes its standard output.
run_program() {
	if [ -n "$runner" ]; then
		timeout 180 sh "$runner" x86_64 "$case_dir/$1"
	else
		(cd "$case_dir" && timeout 60 "./$1")
	fi
}

# Dumps a file made by a case (status 1 with the reason, without elfdump or when it fails).
dump() {
	[ -n "$elfdump" ] || { echo "no elfdump" >> "$case_dir/why"; return 1; }
	timeout 60 "$elfdump" "$@" || { echo "elfdump $* failed" >> "$case_dir/why"; return 1; }
}

# Writes the reason of a failed check of the case and fails.
bad() {
	echo "$*" >> "$case_dir/why"
	return 1
}

# Writes a small program FILE that prints WORD and returns 0.
write_hello() {
	printf '%s\n' '#include <stdio.h>' 'int main(void)' '{' "	printf(\"%s\\n\", \"$2\");" '	return 0;' '}' > "$case_dir/$1"
}

# 1. -c: an object for each operand and no link.
case_1() {
	write_hello a.c one
	write_hello b.c two
	u -c a.c || bad "-c a.c failed" || return 1
	[ -f "$case_dir/a.o" ] || bad "no a.o" || return 1
	[ ! -e "$case_dir/a.out" ] || bad "-c made a.out" || return 1
	dump -h "$case_dir/a.o" > "$case_dir/a.dump" || return 1
	grep -q ' type=REL ' "$case_dir/a.dump" || bad "a.o is not ET_REL" || return 1
	u -c a.c b.c || bad "-c a.c b.c failed" || return 1
	[ -f "$case_dir/b.o" ] || bad "no b.o" || return 1
	[ ! -e "$case_dir/a.out" ] || bad "-c with two operands made a.out" || return 1
}

# 2. -o names the executable; without it the executable is a.out.
case_2() {
	write_hello a.c case2
	u -o out a.c || bad "-o out a.c failed" || return 1
	[ ! -e "$case_dir/a.out" ] || bad "-o out also made a.out" || return 1
	u a.c || bad "a.c alone failed" || return 1
	[ "$(run_program a.out)" = case2 ] || bad "a.out did not print case2" || return 1
	[ "$(run_program out)" = case2 ] || bad "out did not print case2" || return 1
}

# 3. -D name is 1, -D name=value, and -U wins over -D whatever their order.
case_3() {
	printf '%s\n' 'one=ONE' 'seven=SEVEN' '#ifdef GONE' 'gone' '#else' 'kept' '#endif' \
		'#ifdef GONE2' 'gone2' '#else' 'kept2' '#endif' > "$case_dir/d.c"
	u -E -D ONE -D SEVEN=7 -D GONE -U GONE -U GONE2 -D GONE2 d.c > "$case_dir/out" || bad "-E failed" || return 1
	grep -q '^one=1$' "$case_dir/out" || bad "-D ONE is not 1" || return 1
	grep -q '^seven=7$' "$case_dir/out" || bad "-D SEVEN=7 is not 7" || return 1
	grep -q '^kept$' "$case_dir/out" || bad "-U after -D did not win" || return 1
	grep -q '^kept2$' "$case_dir/out" || bad "-U before -D did not win" || return 1
}

# 4. -E writes to the standard output, with a line "# %d \"%s\"" for each included file.
case_4() {
	printf '%s\n' 'int from_header;' > "$case_dir/inc.h"
	printf '%s\n' '#include "inc.h"' 'int from_source;' > "$case_dir/e.c"
	u -E e.c > "$case_dir/out" || bad "-E failed" || return 1
	grep -q '^int from_header;$' "$case_dir/out" || bad "the header's text is not on the standard output" || return 1
	grep -q '^int from_source;$' "$case_dir/out" || bad "the source's text is not on the standard output" || return 1
	grep -q '^# [0-9][0-9]* "\(.*/\)\{0,1\}inc\.h"$' "$case_dir/out" || bad "no line of the form # %d \"%s\" for inc.h" || return 1
	[ ! -e "$case_dir/a.out" ] && [ ! -e "$case_dir/e.o" ] || bad "-E made a file" || return 1
}

# 5. -I directories come before the usual places, in their order; ten of
# them; a "" header is looked for beside the including file first.
case_5() {
	n=1
	args=
	while [ $n -le 10 ]; do
		mkdir -p "$case_dir/i$n"
		args="$args -I i$n"
		n=$((n + 1))
	done
	printf '%s\n' 'pick=first' > "$case_dir/i2/pick.h"
	printf '%s\n' 'pick=second' > "$case_dir/i3/pick.h"
	printf '%s\n' 'last=tenth' > "$case_dir/i10/last.h"
	printf '%s\n' 'near=beside' > "$case_dir/near.h"
	printf '%s\n' 'near=directory' > "$case_dir/i1/near.h"
	printf '%s\n' '#include <pick.h>' '#include <last.h>' '#include "near.h"' > "$case_dir/s.c"
	u -E $args s.c > "$case_dir/out" || bad "-E with ten -I failed" || return 1
	grep -q '^pick=first$' "$case_dir/out" || bad "the earlier -I directory was not searched first" || return 1
	grep -q '^last=tenth$' "$case_dir/out" || bad "the tenth -I directory was not searched" || return 1
	grep -q '^near=beside$' "$case_dir/out" || bad "a \"\" header was not looked for beside the source first" || return 1
}

# 6. -L dir with a later -l name finds libname.a; the standard names c, m,
# pthread, rt and xnet are accepted; l and y are refused (zedBSD has no lex
# or yacc library).
case_6() {
	mkdir -p "$case_dir/lib"
	printf '%s\n' 'int six(void)' '{' '	return 6;' '}' > "$case_dir/six.c"
	printf '%s\n' '#include <stdio.h>' 'int six(void);' 'int main(void)' '{' '	printf("six=%d\n", six());' '	return 0;' '}' > "$case_dir/m.c"
	u -c six.c || bad "-c six.c failed" || return 1
	(cd "$case_dir" && timeout 60 "$archiver" rc lib/libsix.a six.o) || bad "ar failed" || return 1
	u -o m -L lib m.c -l six || bad "-L lib m.c -l six failed" || return 1
	u -o m3 m.c -L lib -l six -l c -l m -l pthread -l rt -l xnet || bad "the standard names c m pthread rt xnet were refused" || return 1
	if u -o m4 m.c -L lib -l six -l l; then
		bad "-l l was accepted"
		return 1
	fi
	if u -o m5 m.c -L lib -l six -l y; then
		bad "-l y was accepted"
		return 1
	fi
	[ "$(run_program m)" = six=6 ] || bad "m did not print six=6" || return 1
}

# 7. -O 0, -O 1 and -O0.
case_7() {
	write_hello a.c seven
	u -O 0 -c a.c || bad "-O 0 failed" || return 1
	u -O 1 -c a.c || bad "-O 1 failed" || return 1
	u -O0 -c a.c || bad "-O0 failed" || return 1
	u -O 1 -o o1 a.c || bad "the -O 1 link failed" || return 1
	[ "$(run_program o1)" = seven ] || bad "the -O 1 program did not print seven" || return 1
}

# 8. -g and -s are accepted; -s leaves no symbol table.
case_8() {
	write_hello a.c eight
	u -g -o g a.c || bad "-g failed" || return 1
	u -s -o s a.c || bad "-s failed" || return 1
	dump -S "$case_dir/g" > "$case_dir/g.dump" || return 1
	dump -S "$case_dir/s" > "$case_dir/s.dump" || return 1
	grep -q ' type=SYMTAB ' "$case_dir/g.dump" || bad "the -g output has no symbol table" || return 1
	if grep -q ' type=SYMTAB ' "$case_dir/s.dump"; then
		bad "the -s output has a symbol table"
		return 1
	fi
	[ "$(run_program s)" = eight ] || bad "the -s program did not print eight" || return 1
}

# 9. -B dynamic makes a dynamically linked executable, -B static one without an interpreter.
case_9() {
	write_hello a.c nine
	u -B dynamic -o dyn a.c || bad "-B dynamic failed" || return 1
	u -B static -o sta a.c || bad "-B static failed" || return 1
	dump -l "$case_dir/dyn" > "$case_dir/dyn.dump" || return 1
	dump -h -l "$case_dir/sta" > "$case_dir/sta.dump" || return 1
	grep -q '^segment INTERP ' "$case_dir/dyn.dump" || bad "-B dynamic has no PT_INTERP" || return 1
	if grep -q '^segment INTERP ' "$case_dir/sta.dump"; then
		bad "-B static has a PT_INTERP"
		return 1
	fi
	grep -q ' type=EXEC ' "$case_dir/sta.dump" || bad "-B static is not ET_EXEC" || return 1
	[ "$(run_program dyn)" = nine ] || bad "the dynamic program did not print nine" || return 1
	[ "$(run_program sta)" = nine ] || bad "the static program did not print nine" || return 1
}

# 10. -G makes a shared library, and with -c objects for one.
case_10() {
	printf '%s\n' 'int ten(void)' '{' '	return 10;' '}' > "$case_dir/x.c"
	u -G -o libx.so x.c || bad "-G -o libx.so failed" || return 1
	dump -h -l "$case_dir/libx.so" > "$case_dir/so.dump" || return 1
	grep -q ' type=DYN ' "$case_dir/so.dump" || bad "libx.so is not ET_DYN" || return 1
	if grep -q '^segment INTERP ' "$case_dir/so.dump"; then
		bad "libx.so has a PT_INTERP"
		return 1
	fi
	u -G -c x.c || bad "-G -c failed" || return 1
	dump -h "$case_dir/x.o" > "$case_dir/o.dump" || return 1
	grep -q ' type=REL ' "$case_dir/o.dump" || bad "x.o is not ET_REL" || return 1
	u -G -o libx2.so x.o || bad "-G -o libx2.so with the -G -c object failed" || return 1
}

# 11. -R dir is the run-time search path; a directory with ':' is refused.
case_11() {
	write_hello a.c eleven
	u -R /opt/xcu17 -o r a.c || bad "-R failed" || return 1
	dump -d "$case_dir/r" > "$case_dir/r.dump" || return 1
	grep -q '^dynamic RUNPATH "/opt/xcu17"$' "$case_dir/r.dump" || bad "no DT_RUNPATH /opt/xcu17" || return 1
	if u -R /a:/b -o r2 a.c; then
		bad "-R /a:/b was accepted"
		return 1
	fi
	[ "$(run_program r)" = eleven ] || bad "r did not print eleven" || return 1
}

# 12. Operands: a .i is not preprocessed again; .o, .a and .so go to the link.
case_12() {
	printf '%s\n' 'int TWELVE = 12;' 'int twelve(void)' '{' '	return TWELVE;' '}' > "$case_dir/t.i"
	u -D 'TWELVE=1 +' -c t.i || bad "t.i was preprocessed again (or did not compile)" || return 1
	printf '%s\n' 'int part(void)' '{' '	return 5;' '}' > "$case_dir/part.c"
	printf '%s\n' 'int arch(void)' '{' '	return 7;' '}' > "$case_dir/arch.c"
	printf '%s\n' 'int shared(void)' '{' '	return 9;' '}' > "$case_dir/shared.c"
	u -c part.c arch.c || bad "-c part.c arch.c failed" || return 1
	(cd "$case_dir" && timeout 60 "$archiver" rc libarch.a arch.o) || bad "ar failed" || return 1
	printf '%s\n' '#include <stdio.h>' 'int twelve(void);' 'int part(void);' 'int arch(void);' \
		'int main(void)' '{' '	printf("%d\n", twelve() + part() + arch());' '	return 0;' '}' > "$case_dir/m.c"
	u -B static -o m m.c t.o part.o libarch.a || bad "the link of .c, .o and .a operands failed" || return 1
	u -G -o libshared.so shared.c || bad "-G shared.c failed" || return 1
	printf '%s\n' 'int shared(void);' 'int main(void)' '{' '	return shared() - 9;' '}' > "$case_dir/n.c"
	u -o n n.c libshared.so || bad "the link with the operand libshared.so failed" || return 1
	dump -d "$case_dir/n" > "$case_dir/n.dump" || return 1
	grep -q '^dynamic NEEDED "libshared\.so"$' "$case_dir/n.dump" || bad "n does not need libshared.so" || return 1
	[ "$(run_program m)" = 24 ] || bad "m did not print 24" || return 1
}

# 13. A compile error: a diagnostic, the other operands still compiled, no
# link, an exit status above 0.
case_13() {
	write_hello good.c good
	printf '%s\n' 'int main(void)' '{' '	return 0 +;' '}' > "$case_dir/bad.c"
	u -o out bad.c good.c
	[ $? -gt 0 ] || bad "the exit status was 0" || return 1
	[ -s "$case_dir/err" ] || bad "no diagnostic on the standard error" || return 1
	[ ! -e "$case_dir/out" ] || bad "out was linked" || return 1
	u -c bad.c good.c
	[ $? -gt 0 ] || bad "the exit status of -c was 0" || return 1
	[ -f "$case_dir/good.o" ] || bad "good.c, after bad.c, was not compiled" || return 1
}

# 14. Options and operands mixed.
case_14() {
	printf '%s\n' '#include <stdio.h>' 'int b(void);' 'int main(void)' '{' '	printf("%d\n", b());' '	return 0;' '}' > "$case_dir/a.c"
	printf '%s\n' 'int b(void)' '{' '	return VALUE;' '}' > "$case_dir/b.c"
	u a.c -o x -D VALUE=14 b.c || bad "a.c -o x -D VALUE=14 b.c failed" || return 1
	[ "$(run_program x)" = 14 ] || bad "x did not print 14" || return 1
}

# 15. A program with _POSIX_C_SOURCE=202405L reads POSIX headers.
case_15() {
	printf '%s\n' '#include <fcntl.h>' '#include <pthread.h>' '#include <signal.h>' '#include <sys/stat.h>' \
		'#include <unistd.h>' '#include <stdio.h>' \
		'#if _POSIX_VERSION < 202405L' '#error _POSIX_VERSION' '#endif' \
		'int main(void)' '{' '	struct stat st;' '	sigset_t set;' '	pthread_t self;' \
		'	self = pthread_self();' '	(void)self;' '	sigemptyset(&set);' \
		'	if (stat(".", &st) != 0 || !S_ISDIR(st.st_mode) || O_RDONLY == O_WRONLY)' '		return 1;' \
		'	printf("%ld\n", (long)_POSIX_VERSION);' '	return 0;' '}' > "$case_dir/p.c"
	u -D _POSIX_C_SOURCE=202405L -o p p.c || bad "the compile with _POSIX_C_SOURCE=202405L failed" || return 1
	[ "$(run_program p)" = 202405 ] || bad "p did not print 202405" || return 1
}

# 16. The page EXAMPLES 2: a multi-threaded program is built with the flags
# getconf gives for POSIX_V8_THREADS_CFLAGS and POSIX_V8_THREADS_LDFLAGS and
# with -l pthread.  The flags are the confstr strings, empty on zedBSD (the
# utility has no -pthread, the threads are in the C library), so getconf
# writes an empty line and the compile accepts what it gave.
case_16() {
	for name in POSIX_V8_THREADS_CFLAGS POSIX_V8_THREADS_LDFLAGS; do
		timeout 60 "$getconf" "$name" > "$case_dir/$name.out" 2> "$case_dir/$name.err"
		[ $? -eq 0 ] || bad "getconf $name failed" || return 1
		[ "$(wc -l < "$case_dir/$name.out")" -eq 1 ] || bad "getconf $name did not write one line" || return 1
		[ -z "$(cat "$case_dir/$name.out")" ] || bad "getconf $name is not empty: $(cat "$case_dir/$name.out")" || return 1
	done
	cflags=$(cat "$case_dir/POSIX_V8_THREADS_CFLAGS.out")
	ldflags=$(cat "$case_dir/POSIX_V8_THREADS_LDFLAGS.out")
	printf '%s\n' '#include <pthread.h>' '#include <stdio.h>' \
		'static void *run(void *arg)' '{' '	*(int *)arg = 16;' '	return arg;' '}' \
		'int main(void)' '{' '	pthread_t thread;' '	void *result;' '	int value;' \
		'	value = 0;' \
		'	if (pthread_create(&thread, NULL, run, &value) != 0)' '		return 1;' \
		'	if (pthread_join(thread, &result) != 0 || result != &value)' '		return 2;' \
		'	printf("%d\n", value);' '	return 0;' '}' > "$case_dir/t.c"
	# The flags are given as words, as the page writes the substitution.
	u $cflags $ldflags -o t t.c -l pthread || bad "the compile with the getconf flags and -l pthread failed" || return 1
	[ "$(run_program t)" = 16 ] || bad "t did not print 16" || return 1
}

# Runs the numbered cases with the utility NAME; writes one line per case
# and leaves the failed numbers in failed and the count of passes in passed.
run_cases() {
	name=$1
	shift
	passed=0
	failed=
	for number in "$@"; do
		case_dir=$work/$name-$number
		mkdir -p "$case_dir"
		: > "$case_dir/why"
		if case_$number; then
			echo "ok $name $number"
			passed=$((passed + 1))
		else
			echo "not ok $name $number: $(tr '\n' ';' < "$case_dir/why")"
			failed="$failed $number"
		fi
	done
}

# c99: the cases whose options and operands the c99 page also has.
if [ -n "$c99" ]; then
	utility=$c99
	run_cases c99 1 2 3 4 5 7 13 14
	if [ -z "$failed" ]; then
		echo "xcu-c99: PASS $passed"
	else
		echo "xcu-c99: FAIL$failed"
	fi
fi

utility=$c17
c17_cases="1 2 3 4 5 6 7 8 9 10 11 12 13 14 15"
[ -z "$getconf" ] || c17_cases="$c17_cases 16"
run_cases c17 $c17_cases
if [ -z "$failed" ]; then
	echo "xcu-c17: PASS $passed"
	exit 0
fi
echo "xcu-c17: FAIL$failed"
exit 1
