#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Checks which names the C library's headers show to a program in each
# language mode: a name of a later ISO C revision (C99, C11) must not be
# visible to a strict C89 program, which may use the name itself, and must be
# visible to a program of that revision.
#
# usage: sh tests/libc-namespace-host-test.sh [options]
#   --iso-only 0|1   0 (the default) checks the ISO C names alone; 1 also
#                    checks the POSIX, XSI and BSD names, which a strict ISO
#                    mode without a feature macro then hides
#   --cc NAME        a compiler to run (repeatable): host-clang, host-gcc,
#                    tree-x86_64, tree-aarch64, tree-riscv64; the default is
#                    every one that is installed
#   --inc I|isystem  one way to put the headers on the path (the default is
#                    both: -I, which checks the headers as a user's own, and
#                    -isystem, which is how a compiler finds them)
#   --mode NAME      one language mode (repeatable); the default is all
#   --header NAME    one header table, as tests/libc-namespace/NAME.txt
#                    (repeatable); the default is every table
#   --tables DIR     the directory of the tables
#   --include DIR    the directory with libc/ and uapi/ of the headers
#   --work DIR       where the programs and the compilers' outputs are kept
#   --verbose        print every program that passed too
#   --first-fail     stop at the first program that fails, without naming
#                    the rows
#
# A table row is "CLASS KIND NAME" (# starts a comment).  CLASS is the
# standard that defines the name: ISO90, ISO99, ISO11, ISO23, POSIX, XSI or
# BSD.  KIND is how a program uses it: macro, func, object or type.  A table
# with the line "@isystem-only" is compiled with -isystem alone, for a header
# that includes others which are not yet clean under -I.  A table with the
# line "@no-gcc-c++" is not compiled by gcc as C++, for a header that includes
# <uapi/signal.h>, whose _Static_assert g++ does not take.
#
# For each header, compiler, path form and mode, one program per class is
# compiled.  When the class is visible in the mode, the program uses every
# name of the class.  When it is hidden, the program defines the macros
# itself and declares the other names as its own objects, both before and
# after the header, so a name the header shows makes the compilation fail.
# The compilations use -pedantic-errors -Werror -Wall.
#
# The last line is "libc-namespace: PASS <n>" (n programs compiled) or
# "libc-namespace: FAIL <f> of <n>".
#

set -u

usage="usage: sh libc-namespace-host-test.sh [--iso-only 0|1] [--cc NAME]... [--inc I|isystem] [--mode NAME]... [--header NAME]... [--tables DIR] [--include DIR] [--work DIR] [--verbose] [--first-fail]"

script_dir=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$script_dir/.." && pwd)

iso_only=0
ccs=
incs="I isystem"
modes=
headers=
tables=$root/tests/libc-namespace
include=$root/include
work=${TMPDIR:-$root/build/tmp}/libc-namespace
verbose=0
first_fail=0

# Reads the options.
while [ $# -gt 0 ]; do
	case $1 in
	--iso-only)
		[ $# -ge 2 ] || { echo "$usage" >&2; exit 2; }
		iso_only=$2
		shift 2
		;;
	--cc)
		[ $# -ge 2 ] || { echo "$usage" >&2; exit 2; }
		ccs="$ccs $2"
		shift 2
		;;
	--inc)
		[ $# -ge 2 ] || { echo "$usage" >&2; exit 2; }
		incs=$2
		shift 2
		;;
	--mode)
		[ $# -ge 2 ] || { echo "$usage" >&2; exit 2; }
		modes="$modes $2"
		shift 2
		;;
	--header)
		[ $# -ge 2 ] || { echo "$usage" >&2; exit 2; }
		headers="$headers $2"
		shift 2
		;;
	--tables)
		[ $# -ge 2 ] || { echo "$usage" >&2; exit 2; }
		tables=$2
		shift 2
		;;
	--include)
		[ $# -ge 2 ] || { echo "$usage" >&2; exit 2; }
		include=$2
		shift 2
		;;
	--work)
		[ $# -ge 2 ] || { echo "$usage" >&2; exit 2; }
		work=$2
		shift 2
		;;
	--verbose)
		verbose=1
		shift
		;;
	--first-fail)
		first_fail=1
		shift
		;;
	*)
		echo "$usage" >&2
		exit 2
		;;
	esac
done

case $iso_only in
0|1) ;;
*)
	echo "$usage" >&2
	exit 2
	;;
esac
case $incs in
I|isystem|"I isystem") ;;
*)
	echo "$usage" >&2
	exit 2
	;;
esac
if [ ! -d "$include/libc" ] || [ ! -d "$include/uapi" ]; then
	echo "libc-namespace: $include has no libc/ and uapi/" >&2
	exit 2
fi
if [ ! -d "$tables" ]; then
	echo "libc-namespace: $tables is not a directory" >&2
	exit 2
fi

tree_clang=$root/build/llvm/bin/clang

# Prints the compiler command of the compiler named $1, or nothing when it is
# not installed.  The headers of a host build ask for zedBSD's definitions
# with KERN_UAPI_NATIVE; the tree's clang targets zedBSD itself.
compiler_command() {
	case $1 in
	host-clang)
		command -v clang >/dev/null 2>&1 && echo "clang -DKERN_UAPI_NATIVE"
		;;
	host-gcc)
		command -v gcc >/dev/null 2>&1 && echo "gcc -DKERN_UAPI_NATIVE"
		;;
	tree-x86_64|tree-aarch64|tree-riscv64)
		if [ -x "$tree_clang" ]; then
			echo "$tree_clang --target=${1#tree-}-unknown-zedbsd"
		fi
		;;
	*)
		;;
	esac
}

if [ -z "$ccs" ]; then
	ccs="host-clang host-gcc tree-x86_64 tree-aarch64 tree-riscv64"
	available=
	for name in $ccs; do
		if [ -n "$(compiler_command "$name")" ]; then
			available="$available $name"
		fi
	done
	ccs=$available
fi
for name in $ccs; do
	if [ -z "$(compiler_command "$name")" ]; then
		echo "libc-namespace: compiler $name is not available" >&2
		exit 2
	fi
done

all_modes="c89 ansi c99 c11 c17 c23 gnu89 gnu17 c89+posix2008 c89+xopen700 c99+posix2024 c11+default c++98 c++17"
if [ -z "$modes" ]; then
	modes=$all_modes
fi

# Sets the facts of the language mode $1:
#   mode_flags   the compiler's flags
#   mode_cxx     1 for C++, with mode_ext and mode_warnings of its file and its
#                warning flags
#   mode_iso     the newest ISO C revision whose names the mode shows
#                (0 for C90, 1 for C99, 2 for C11, 3 for C23)
#   mode_posix, mode_xsi, mode_bsd
#                1 when the mode shows the POSIX, XSI and BSD names
# A strict compilation shows the ISO names of its own revision, and the
# POSIX feature macros ask for the revision POSIX is built on (C99 for
# POSIX.1-2001 and later, C11 for POSIX.1-2024).  The compilers' GNU modes
# and C++ show every name.
set_mode() {
	mode_cxx=0
	mode_ext=c
	mode_warnings="-pedantic-errors -Werror -Wall"
	mode_posix=0
	mode_xsi=0
	mode_bsd=0
	case $1 in
	c89)
		mode_flags="-std=c89"
		mode_iso=0
		;;
	ansi)
		mode_flags="-ansi"
		mode_iso=0
		;;
	c99)
		mode_flags="-std=c99"
		mode_iso=1
		;;
	c11)
		mode_flags="-std=c11"
		mode_iso=2
		;;
	c17)
		mode_flags="-std=c17"
		mode_iso=2
		;;
	c23)
		mode_flags="-std=c23"
		mode_iso=3
		;;
	gnu89)
		mode_flags="-std=gnu89"
		mode_iso=3
		mode_posix=1
		mode_xsi=1
		mode_bsd=1
		;;
	gnu17)
		mode_flags="-std=gnu17"
		mode_iso=3
		mode_posix=1
		mode_xsi=1
		mode_bsd=1
		;;
	c89+posix2008)
		mode_flags="-std=c89 -D_POSIX_C_SOURCE=200809L"
		mode_iso=1
		mode_posix=1
		;;
	c89+xopen700)
		mode_flags="-std=c89 -D_XOPEN_SOURCE=700"
		mode_iso=1
		mode_posix=1
		mode_xsi=1
		;;
	c99+posix2024)
		mode_flags="-std=c99 -D_POSIX_C_SOURCE=202405L"
		mode_iso=2
		mode_posix=1
		;;
	c11+default)
		mode_flags="-std=c11 -D_DEFAULT_SOURCE"
		mode_iso=3
		mode_posix=1
		mode_xsi=1
		mode_bsd=1
		;;
	c++98)
		mode_flags="-x c++ -std=c++98"
		mode_cxx=1
		mode_ext=cpp
		mode_warnings="-pedantic-errors -Werror"
		mode_iso=3
		mode_posix=1
		mode_xsi=1
		mode_bsd=1
		;;
	c++17)
		mode_flags="-x c++ -std=c++17"
		mode_cxx=1
		mode_ext=cpp
		mode_warnings="-pedantic-errors -Werror"
		mode_iso=3
		mode_posix=1
		mode_xsi=1
		mode_bsd=1
		;;
	*)
		echo "libc-namespace: no mode named $1" >&2
		exit 2
		;;
	esac
}

# Prints 1 when the names of class $1 are visible in the current mode, 0 when
# they are hidden, and "skip" when this run does not check the class.
class_visible() {
	case $1 in
	ISO90)
		echo 1
		;;
	ISO99)
		[ "$mode_iso" -ge 1 ] && echo 1 || echo 0
		;;
	ISO11)
		[ "$mode_iso" -ge 2 ] && echo 1 || echo 0
		;;
	ISO23)
		[ "$mode_iso" -ge 3 ] && echo 1 || echo 0
		;;
	POSIX)
		[ "$iso_only" -eq 1 ] && echo "$mode_posix" || echo skip
		;;
	XSI)
		[ "$iso_only" -eq 1 ] && echo "$mode_xsi" || echo skip
		;;
	BSD)
		[ "$iso_only" -eq 1 ] && echo "$mode_bsd" || echo skip
		;;
	esac
}

# Writes the program that checks the rows of class $2 of table $1 (its header
# is $3) to file $5, as visible ($4 is 1) or hidden ($4 is 0).  $6 is the one
# name to check, or empty for the whole class.
write_program() {
	awk -v table="$1" -v cls="$2" -v hdr="$3" -v visible="$4" -v only="${6:-}" '
	BEGIN { nm = 0; no = 0 }
	function row() {
		return $1 == cls && (only == "" || $3 == only)
	}
	/^[ \t]*(#|@|$)/ { next }
	row() && $2 == "macro" { macros[nm] = $3; nm++ }
	row() && $2 != "macro" { others[no] = $3; kinds[no] = $2; no++ }
	END {
		if (visible == 1) {
			print "#include <" hdr ">"
			for (i = 0; i < nm; i++)
				printf "#ifndef %s\n#error %s is not visible\n#endif\n", macros[i], macros[i]
			body = ""
			for (i = 0; i < no; i++) {
				if (kinds[i] == "type")
					printf "extern %s *visible_type_%d;\n", others[i], i
				else
					body = body "\t(void)sizeof(&" others[i] ");\n"
			}
			printf "int main(void)\n{\n%s\treturn 0;\n}\n", body
			exit
		}
		for (i = 0; i < nm; i++)
			printf "#define %s \"user\"\n", macros[i]
		for (i = 0; i < no; i++)
			printf "static char %s[3];\n", others[i]
		print "#include <" hdr ">"
		for (i = 0; i < nm; i++)
			printf "static const char before_%d[] = %s;\n", i, macros[i]
		for (i = 0; i < nm; i++)
			printf "#define %s \"user\"\n", macros[i]
		for (i = 0; i < nm; i++)
			printf "static const char after_%d[] = %s;\n", i, macros[i]
		for (i = 0; i < no; i++)
			printf "static char %s[3];\n", others[i]
		printf "int main(void)\n{\n\treturn 0"
		for (i = 0; i < nm; i++)
			printf " + before_%d[0] + after_%d[0]", i, i
		for (i = 0; i < no; i++)
			printf " + %s[0]", others[i]
		printf ";\n}\n"
	}' "$1" > "$5"
}

# Checks the rows of a table: each is CLASS KIND NAME with a class and a kind
# that this runner knows.
check_table() {
	awk -v table="$1" '
	/^[ \t]*(#|@|$)/ { next }
	{
		if (NF != 3 || $1 !~ /^(ISO90|ISO99|ISO11|ISO23|POSIX|XSI|BSD)$/ ||
		    $2 !~ /^(macro|func|object|type)$/) {
			printf "libc-namespace: %s:%d: bad row: %s\n", table, NR, $0
			bad = 1
		}
	}
	END { exit bad }' "$1"
}

# Compiles program $1 with the current compiler, path form and mode.  The
# compiler's output is kept in $1.log.
compile_program() {
	# shellcheck disable=SC2086
	$cc_command $mode_flags $mode_warnings $path_flags -fsyntax-only "$1" > "$1.log" 2>&1
}

total=0
failed=0

# Compiles the program of class $2 of table $1 as visible ($3 is 1) or hidden
# ($3 is 0) and reports it.  A failure is reported again row by row, to name
# the rows that failed.
run_class() {
	table=$1
	cls=$2
	visible=$3
	header=$(basename "$table" .txt).h
	label="$header $cc_name -$inc_form $mode_name $cls"
	prog=$work/prog.$mode_ext
	write_program "$table" "$cls" "$header" "$visible" "$prog"
	total=$((total + 1))
	if compile_program "$prog"; then
		if [ "$verbose" -eq 1 ]; then
			echo "ok: $label ($( [ "$visible" -eq 1 ] && echo visible || echo hidden))"
		fi
		return
	fi
	failed=$((failed + 1))
	state=hidden
	if [ "$visible" -eq 1 ]; then
		state=visible
	fi
	echo "FAIL: $label: names should be $state"
	if [ "$first_fail" -eq 1 ]; then
		echo "libc-namespace: FAIL $failed of $total"
		exit 1
	fi
	names=$(awk -v cls="$cls" '/^[ \t]*(#|@|$)/ { next } $1 == cls { print $3 }' "$table")
	for name in $names; do
		write_program "$table" "$cls" "$header" "$visible" "$work/row.$mode_ext" "$name"
		if ! compile_program "$work/row.$mode_ext"; then
			echo "	$name: $(grep -E 'error' "$work/row.$mode_ext.log" | head -n 1)"
		fi
	done
}

mkdir -p "$work" || exit 2

# Runs every table, compiler, path form and mode.
if [ -z "$headers" ]; then
	headers=$(cd "$tables" && ls ./*.txt 2>/dev/null | sed -e 's|^\./||' -e 's|\.txt$||')
fi
for name in $headers; do
	table=$tables/$name.txt
	if [ ! -f "$table" ]; then
		echo "libc-namespace: $table is not a file" >&2
		exit 2
	fi
	check_table "$table" || exit 2
	classes=$(awk '/^[ \t]*(#|@|$)/ { next } { print $1 }' "$table" | LC_ALL=C sort -u)
	gcc_cxx=1
	if grep -q '^@no-gcc-c++' "$table"; then
		gcc_cxx=0
	fi
	forms=$incs
	if grep -q '^@isystem-only' "$table"; then
		forms=isystem
	fi
	for cc_name in $ccs; do
		cc_command=$(compiler_command "$cc_name")
		for inc_form in $forms; do
			if [ "$inc_form" = I ]; then
				path_flags="-nostdinc -I$include/libc -I$include"
			else
				path_flags="-nostdinc -isystem $include/libc -isystem $include"
			fi
			for mode_name in $modes; do
				set_mode "$mode_name"
				if [ "$cc_name" = host-gcc ] && [ "$mode_cxx" -eq 1 ] && [ "$gcc_cxx" -eq 0 ]; then
					continue
				fi
				for cls in $classes; do
					visible=$(class_visible "$cls")
					if [ "$visible" = skip ]; then
						continue
					fi
					run_class "$table" "$cls" "$visible"
				done
			done
		done
	done
done

# Reports the run.
if [ "$failed" -ne 0 ]; then
	echo "libc-namespace: FAIL $failed of $total"
	exit 1
fi
echo "libc-namespace: PASS $total"
exit 0
