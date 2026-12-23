#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Checks that <assert.h> defines assert again at every inclusion, from the
# state of NDEBUG at that point (ISO C 7.2), that static_assert is usable,
# and that the same holds when the header is reached through a wrapper that
# uses #include_next (the shape of gnulib's assert.h).  Each check is
# reported as ok or with its first diagnostic.  The last line is
# "assert-reinclude: PASS <n>" (n checks) or "assert-reinclude: FAIL <n>"
# (n checks that failed).
#
# usage: sh assert-reinclude.sh --std c11|c17|c23|c++17 --cc CC [--sysroot DIR] [--target T]
#
# The checks run twice, once with <assert.h> found directly and once with
# a directory that holds a wrapper assert.h ("#include_next <assert.h>")
# placed first in the include path:
#   reinclude  "#include <assert.h>", "#undef assert", "#include <assert.h>"
#              compile, and assert expands to a call of __libc_assert_fail
#   ndebug     the expansion of assert (compiler's -E) is ((void)0) after
#              "#define NDEBUG" and an inclusion, and is a call of
#              __libc_assert_fail again after "#undef NDEBUG" and one more
#              inclusion
#   static     static_assert(1, ...) compiles and static_assert(0, ...)
#              does not (a C++17 or C23 compiler has it as a keyword)
#   config     the idiom of a configuration header ("#if !defined assert",
#              include, "#undef assert", "#endif"), then the real inclusion
#              and the uses of assert and static_assert, compiles
# With --sysroot the headers are taken from DIR/usr/include alone
# (-nostdinc -isystem DIR/usr/include), as header-sweep.sh does; without it
# the compiler's own search applies.  --target T is given to CC as
# --target=T.  The programs and the compilers' outputs are kept in
# ${TMPDIR:-/tmp}/assert-reinclude.PID.
#

set -u

usage="usage: sh assert-reinclude.sh --std c11|c17|c23|c++17 --cc CC [--sysroot DIR] [--target T]"

# Refuses a call without arguments with the usage line.
if [ $# -eq 0 ]; then
	echo "$usage" >&2
	exit 2
fi

# Reads the options.
std=
compiler=
sysroot=
target=
while [ $# -gt 0 ]; do
	case $1 in
	--std)
		[ $# -ge 2 ] || { echo "$usage" >&2; exit 2; }
		std=$2
		shift 2
		;;
	--cc)
		[ $# -ge 2 ] || { echo "$usage" >&2; exit 2; }
		compiler=$2
		shift 2
		;;
	--sysroot)
		[ $# -ge 2 ] || { echo "$usage" >&2; exit 2; }
		sysroot=$2
		shift 2
		;;
	--target)
		[ $# -ge 2 ] || { echo "$usage" >&2; exit 2; }
		target=$2
		shift 2
		;;
	*)
		echo "$usage" >&2
		exit 2
		;;
	esac
done

# Refuses a language other than the four the checks are for, and a missing
# compiler.
suffix=c
case $std in
c11|c17|c23) ;;
c++17) suffix=cpp ;;
*)
	echo "$usage" >&2
	exit 2
	;;
esac
if [ -z "$compiler" ]; then
	echo "$usage" >&2
	exit 2
fi

# Builds the flags every compilation shares.
flags="-std=$std"
if [ -n "$target" ]; then
	flags="$flags --target=$target"
fi
if [ -n "$sysroot" ]; then
	if [ ! -d "$sysroot/usr/include" ]; then
		echo "assert-reinclude: $sysroot/usr/include is not a directory" >&2
		exit 2
	fi
	flags="$flags --sysroot=$sysroot -nostdinc -isystem $sysroot/usr/include"
fi

work=${TMPDIR:-/tmp}/assert-reinclude.$$
mkdir -p "$work/wrap" || exit 2

# The wrapper header, in the shape of gnulib's.
printf '#pragma GCC system_header\n#include_next <assert.h>\n' > "$work/wrap/assert.h"

# Compiles program $1 (named $2) with the extra flags $3 and sets
# diagnostic to the compiler's first error line (its first line when no
# line says error) when the compilation fails.
compile_program() {
	$compiler $flags $3 -c "$1" -o "$work/$2.o" > "$work/$2.log" 2>&1
	status=$?
	if [ $status -ne 0 ]; then
		diagnostic=$(grep -i 'error' "$work/$2.log" | head -n 1)
		if [ -z "$diagnostic" ]; then
			diagnostic=$(head -n 1 "$work/$2.log")
		fi
		if [ -z "$diagnostic" ]; then
			diagnostic="the compiler failed without a diagnostic"
		fi
	fi
	return $status
}

# Preprocesses program $1 (named $2) with the extra flags $3 into
# $work/$2.i with every space and tab removed, and sets diagnostic when
# the preprocessor fails.  -P leaves out the line markers, which would
# divide a line at the text that comes from a macro of a system header.
preprocess_program() {
	$compiler $flags $3 -E -P "$1" > "$work/$2.raw" 2> "$work/$2.log"
	status=$?
	if [ $status -ne 0 ]; then
		diagnostic=$(grep -i 'error' "$work/$2.log" | head -n 1)
		if [ -z "$diagnostic" ]; then
			diagnostic="the preprocessor failed without a diagnostic"
		fi
		return $status
	fi
	tr -d ' \t' < "$work/$2.raw" > "$work/$2.i"
	return 0
}

# Tells whether the line of the function $2 in $work/$1.i holds the text $3.
marker_has() {
	line=$(grep "^int$2(" "$work/$1.i" | head -n 1)
	case $line in
	*"$3"*) return 0 ;;
	esac
	diagnostic="the line of $2() is \"$line\", expected it to hold \"$3\""
	return 1
}

# The checks.  Each sets diagnostic and returns nonzero on failure.  $1 is
# the name of the variant and $2 its extra flags.

check_reinclude() {
	program=$work/$1-reinclude.$suffix
	cat > "$program" <<'PROGRAM'
#include <assert.h>
#undef assert
#include <assert.h>
int f(int x) { assert(x); return 0; }
int mark_use(void) { return (assert(1), 0); }
PROGRAM
	compile_program "$program" "$1-reinclude" "$2" || return 1
	preprocess_program "$program" "$1-reinclude" "$2" || return 1
	marker_has "$1-reinclude" mark_use __libc_assert_fail || return 1
	return 0
}

check_ndebug() {
	program=$work/$1-ndebug.$suffix
	cat > "$program" <<'PROGRAM'
#include <assert.h>
int mark_first(void) { return (assert(1), 0); }
#undef assert
#define NDEBUG
#include <assert.h>
int mark_ndebug(void) { return (assert(1), 0); }
int g(int x) { assert(x); return 0; }
#undef assert
#undef NDEBUG
#include <assert.h>
int mark_again(void) { return (assert(1), 0); }
int h(int x) { assert(x); return 0; }
PROGRAM
	compile_program "$program" "$1-ndebug" "$2" || return 1
	preprocess_program "$program" "$1-ndebug" "$2" || return 1
	marker_has "$1-ndebug" mark_first __libc_assert_fail || return 1
	marker_has "$1-ndebug" mark_ndebug 'return(((void)0),0);' || return 1
	marker_has "$1-ndebug" mark_again __libc_assert_fail || return 1
	return 0
}

check_static() {
	program=$work/$1-static-ok.$suffix
	printf '#include <assert.h>\nstatic_assert(1, "one");\nint f(void) { return 0; }\n' > "$program"
	compile_program "$program" "$1-static-ok" "$2" || return 1
	program=$work/$1-static-bad.$suffix
	printf '#include <assert.h>\nstatic_assert(0, "zero");\nint f(void) { return 0; }\n' > "$program"
	if compile_program "$program" "$1-static-bad" "$2"; then
		diagnostic="static_assert(0, ...) compiled"
		return 1
	fi
	diagnostic=
	return 0
}

check_config() {
	program=$work/$1-config.$suffix
	cat > "$program" <<'PROGRAM'
#if !defined assert
 #include <assert.h>
 #undef assert
#endif
#include <assert.h>
static_assert(1, "two");
int main(int c, char **v) { (void)v; assert(c > 0); return 0; }
PROGRAM
	compile_program "$program" "$1-config" "$2" || return 1
	return 0
}

# Runs the four checks of a variant ($1 its name, $2 its extra flags).
checked=0
failed=0
run_variant() {
	for check in reinclude ndebug static config; do
		checked=$((checked + 1))
		diagnostic=
		if "check_$check" "$1" "$2"; then
			echo "$1-$check: ok"
		else
			failed=$((failed + 1))
			echo "$1-$check: error $diagnostic"
		fi
	done
}

run_variant direct ""
run_variant wrapper "-I $work/wrap"

# Reports the checks.
if [ $failed -ne 0 ]; then
	echo "assert-reinclude: FAIL $failed"
	exit 1
fi
echo "assert-reinclude: PASS $checked"
exit 0
