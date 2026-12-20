#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Compiles every header of include/libc (the subdirectories included), one at a time
# after a POSIX or an XSI feature macro, and reports each as ok or with its
# first diagnostic.  The last line is "header-sweep: PASS <n>" (n headers
# compiled) or "header-sweep: FAIL <n>" (n headers with an error).
#
# usage: sh header-sweep.sh --std c89|c11|c17|c23 --cc CC [--sysroot DIR] [--target T]
#
# Each header NAME is compiled twice with "CC -std=STD -c": once in a
# program of the two lines "#define _POSIX_C_SOURCE 202405L" and
# "#include <NAME>", once with "#define _XOPEN_SOURCE 800" instead.  The
# header is ok when both compile.  The Khronos extension headers that are
# defined to follow their API's header (EGL/eglext.h after EGL/egl.h,
# GLES2/gl2ext.h after GLES2/gl2.h) get that header included first.
# With --sysroot the headers are taken from DIR/usr/include alone
# (-nostdinc -isystem DIR/usr/include, the way the tree builds against its
# sysroot), so a compiler's own headers do not stand in for the C
# library's; without it the compiler's own search applies (the running
# system's headers on zedBSD).  --target T is given to CC as --target=T.
# In the c89 mode the headers named in header-sweep-c89-skip.txt (the
# first word of each line that is not empty and does not start with #)
# are reported as skipped and not compiled; the c11, c17 and c23 modes
# compile every header.  The programs and the
# compilers' outputs are kept in
# ${TMPDIR:-/tmp}/header-sweep.PID.
#

set -u

usage="usage: sh header-sweep.sh --std c89|c11|c17|c23 --cc CC [--sysroot DIR] [--target T]"

# Refuses a call without arguments with the usage line.
if [ $# -eq 0 ]; then
	echo "$usage" >&2
	exit 2
fi

script_dir=$(cd "$(dirname "$0")" && pwd)
tree=$(cd "$script_dir/../../../.." && pwd)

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

# Refuses a language other than the four the sweep is for, and a missing compiler.
case $std in
c89|c11|c17|c23) ;;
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
		echo "header-sweep: $sysroot/usr/include is not a directory" >&2
		exit 2
	fi
	flags="$flags --sysroot=$sysroot -nostdinc -isystem $sysroot/usr/include"
fi

# Reads the headers the c89 mode leaves out.
skip_list=$script_dir/header-sweep-c89-skip.txt
skipped_names=
if [ "$std" = c89 ] && [ -f "$skip_list" ]; then
	skipped_names=$(sed -e 's/[[:space:]].*$//' -e '/^#/d' -e '/^$/d' "$skip_list")
fi

work=${TMPDIR:-/tmp}/header-sweep.$$
mkdir -p "$work" || exit 2

# Tells whether the c89 mode leaves header $1 out.
is_skipped() {
	for skipped in $skipped_names; do
		if [ "$skipped" = "$1" ]; then
			return 0
		fi
	done
	return 1
}

# Prints the header that header $1 is defined to follow, if any: a
# Khronos extension header declares its prototypes with the types of its
# API's header and does not include that header itself.
prerequisite() {
	case $1 in
	EGL/eglext.h) echo EGL/egl.h ;;
	GLES2/gl2ext.h) echo GLES2/gl2.h ;;
	esac
}

# Compiles the program of feature macro $2 that includes header $1 (files
# named $3), and sets diagnostic to the compiler's first error line (its
# first line when no line says error) when the compilation fails.
compile_one() {
	program=$work/$3.c
	printf '#define %s\n' "$2" > "$program"
	before=$(prerequisite "$1")
	if [ -n "$before" ]; then
		printf '#include <%s>\n' "$before" >> "$program"
	fi
	printf '#include <%s>\n' "$1" >> "$program"
	$compiler $flags -c "$program" -o "$work/$3.o" > "$work/$3.log" 2>&1
	if [ $? -eq 0 ]; then
		return 0
	fi
	diagnostic=$(grep -i 'error' "$work/$3.log" | head -n 1)
	if [ -z "$diagnostic" ]; then
		diagnostic=$(head -n 1 "$work/$3.log")
	fi
	if [ -z "$diagnostic" ]; then
		diagnostic="the compiler failed without a diagnostic"
	fi
	return 1
}

# Compiles every header with both feature macros and reports it.
compiled=0
failed=0
headers=$(cd "$tree/include/libc" && find . -type f -name '*.h' | sed 's|^\./||' | LC_ALL=C sort)
for header in $headers; do
	if is_skipped "$header"; then
		echo "$header: skipped"
		continue
	fi
	compiled=$((compiled + 1))
	stem=$(echo "$header" | tr '/.' '__')
	diagnostic=
	if compile_one "$header" "_POSIX_C_SOURCE 202405L" "$stem-posix" &&
	    compile_one "$header" "_XOPEN_SOURCE 800" "$stem-xsi"; then
		echo "$header: ok"
		continue
	fi
	failed=$((failed + 1))
	echo "$header: error $diagnostic"
done

# Reports the sweep.
if [ $failed -ne 0 ]; then
	echo "header-sweep: FAIL $failed"
	exit 1
fi
echo "header-sweep: PASS $compiled"
exit 0
