#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Runs the conformance test programs in the IR interpreter on the host
# (--interp) or as zedBSD programs under QEMU (--qemu), and judges each by
# its exit status, the absence of "not ok" lines and its last line.  The
# last line is "run-c90: PASS n/m" or "run-c90: FAIL <names>".
#
# usage: sh run-c90.sh --interp [-O0|-O1] [--target T] [--suite c90|c99|c17] [NAME...] | --qemu ARCH [--static|--dynamic] [-O0|-O1] --tools DIR --out DIR
#
# The --interp mode runs every program of the suite that has one translation
# unit (the ones listed in multi.list have two or more, which the
# interpreter, with one module for one file, cannot link; they run under
# QEMU), through ccrun with the tree's headers.  The ccrun to use is
# $ZCC_HOST_BIN/ccrun, or build/ws425-host/bin/ccrun of the tree (made by
# run-host.sh).  A program passes when ccrun ends with "ccrun: exit 0", the
# line before is "c90: NAME PASS n" (or "c99:"/"c17:" for the other suites)
# and no line starts with "not ok".
#

set -u

usage="usage: sh run-c90.sh --interp [-O0|-O1] [--target T] [--suite c90|c99|c17] [NAME...] | --qemu ARCH [--static|--dynamic] [-O0|-O1] --tools DIR --out DIR"

# Refuses a call without arguments with the usage line.
if [ $# -eq 0 ]; then
	echo "$usage" >&2
	exit 2
fi

script_dir=$(cd "$(dirname "$0")" && pwd)
tree=$(cd "$script_dir/../../../.." && pwd)

# Reads the mode and its options.
mode=$1
shift
optimize=-O0
target=x86_64
suite=c90
names=

case $mode in
--interp) ;;
--qemu)
	echo "run-c90: the --qemu mode is not written yet" >&2
	exit 2
	;;
*)
	echo "$usage" >&2
	exit 2
	;;
esac

while [ $# -gt 0 ]; do
	case $1 in
	-O0|-O1)
		optimize=$1
		;;
	--target)
		if [ $# -lt 2 ]; then
			echo "$usage" >&2
			exit 2
		fi
		target=$2
		shift
		;;
	--suite)
		if [ $# -lt 2 ]; then
			echo "$usage" >&2
			exit 2
		fi
		suite=$2
		shift
		;;
	-*)
		echo "$usage" >&2
		exit 2
		;;
	*)
		names="$names $1"
		;;
	esac
	shift
done

case $suite in
c90|c99|c17) ;;
*)
	echo "$usage" >&2
	exit 2
	;;
esac

# Finds the tools: ccrun of the host build, and the suite's programs.
ccrun=${ZCC_HOST_BIN:-$tree/build/ws425-host/bin}/ccrun
if [ ! -x "$ccrun" ]; then
	echo "run-c90: no ccrun at $ccrun (run tests/run-host.sh all first)" >&2
	exit 2
fi

suite_dir=$script_dir/$suite
multi_list=$suite_dir/multi.list

# Lists the programs to run: the names given, or every program of the suite with one translation unit.
if [ -z "$names" ]; then
	for file in "$suite_dir"/*.c; do
		name=$(basename "$file" .c)
		case $name in
		*-a|*-b) continue ;;
		esac
		names="$names $name"
	done
	if [ -f "$multi_list" ]; then
		for multi in $(cat "$multi_list"); do
			names="$names $multi"
		done
	fi
fi

work=${TMPDIR:-/tmp}/run-c90.$$
mkdir -p "$work"

total=0
passed=0
failed=
skipped=

for name in $names; do
	# A program with two or more translation units is left for the QEMU mode.
	is_multi=0
	if [ -f "$multi_list" ]; then
		for multi in $(cat "$multi_list"); do
			if [ "$multi" = "$name" ]; then
				is_multi=1
			fi
		done
	fi
	if [ $is_multi -eq 1 ]; then
		skipped="$skipped $name"
		continue
	fi

	total=$((total + 1))
	source=$suite_dir/$name.c
	if [ ! -f "$source" ]; then
		echo "run-c90: no program $name"
		failed="$failed $name"
		continue
	fi

	# Runs the program in the interpreter with the tree's headers as system headers.
	timeout 60 "$ccrun" -std=c89 -nostdinc -isystem "$tree/include/libc" -isystem "$tree/include" \
		$optimize --target "$target" "$source" > "$work/$name.out" 2> "$work/$name.err"
	status=$?

	# The last line is ccrun's, the line before it the program's own.
	last=$(tail -n 1 "$work/$name.out")
	summary=$(tail -n 2 "$work/$name.out" | head -n 1)
	bad=0
	if [ $status -ne 0 ]; then
		bad=1
	fi
	if [ "$last" != "ccrun: exit 0" ]; then
		bad=1
	fi
	case $summary in
	"$suite: $name PASS "*) ;;
	*) bad=1 ;;
	esac
	if grep -q '^not ok' "$work/$name.out"; then
		bad=1
	fi

	if [ $bad -eq 0 ]; then
		passed=$((passed + 1))
	else
		failed="$failed $name"
		echo "run-c90: $name failed (status $status): $last"
		grep '^not ok' "$work/$name.out" | head -n 5
		head -n 3 "$work/$name.err"
	fi
done

if [ -n "$skipped" ]; then
	echo "run-c90: left for QEMU (two or more units):$skipped"
fi

# The summary line.
if [ -z "$failed" ] && [ $total -gt 0 ]; then
	echo "run-c90: PASS $passed/$total"
	exit 0
fi

echo "run-c90: FAIL$failed"
exit 1
