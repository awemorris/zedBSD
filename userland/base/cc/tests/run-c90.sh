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
# last line is "run-c90: PASS n/m" or "run-c90: FAIL <names>".  Each suite
# is compiled in its own language: -std=c89 for c90, -std=c99 for c99,
# -std=c11 for c11, -std=c17 for c17 and -std=c23 for c23.  The c11 suite
# runs the programs of tests/c17 (without the ones that check a value only
# C17 defines), the other suites the programs of the directory of the same
# name.
#
# usage: sh run-c90.sh --interp [-O0|-O1] [--target T] [--suite c90|c99|c11|c17|c23] [NAME...]
#        sh run-c90.sh --qemu ARCH [--static|--dynamic] [-O0|-O1] [--suite S] --tools DIR --sysroot DIR --out DIR [NAME...]
#
# The --interp mode runs every program of the suite that has one translation
# unit (the ones listed in multi.list have two or more, which the
# interpreter, with one module for one file, cannot link; they run under
# QEMU), through ccrun with the tree's headers.  The programs listed in
# qemu.list (threads, library functions the interpreter does not run) are
# also left to the guest.  The ccrun to use is
# $ZCC_HOST_BIN/ccrun, or build/ws425-host/bin/ccrun of the tree (made by
# run-host.sh).  A program passes when ccrun ends with "ccrun: exit 0", the
# line before is "c90: NAME PASS n" (or "c99:"/"c17:"/"c23:" for the other
# suites; the c11 suite's programs say "c17:") and no line starts with
# "not ok".
#
# The --qemu mode builds every program of the suite (a program listed in
# multi.list from all of its NAME-*.c files, and NAME.c too when there is
# no NAME-a.c) with the cross cc in --tools
# DIR for ARCH against the sysroot, into OUT/bin, and runs each in a guest
# through the program named by the environment variable ZCC_GUEST_RUN,
# called as "$ZCC_GUEST_RUN ARCH BINARY [ARGUMENT...]": its standard output
# is the program's and its exit status the program's.  A program is given
# the arguments its first comment asks for (program_arguments below).  A
# program passes when it was built, its status is 0, its last line is
# "c90: NAME PASS n" and no line starts with "not ok".  The outputs are
# kept in OUT/log.
#

set -u

usage="usage: sh run-c90.sh --interp [-O0|-O1] [--target T] [--suite c90|c99|c11|c17|c23] [NAME...] | --qemu ARCH [--static|--dynamic] [-O0|-O1] [--suite S] --tools DIR --sysroot DIR --out DIR [NAME...]"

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
link=-static
tools=
sysroot=
outdir=

case $mode in
--interp) ;;
--qemu)
	if [ $# -lt 1 ]; then
		echo "$usage" >&2
		exit 2
	fi
	target=$1
	shift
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
	--static|--dynamic)
		if [ "$mode" != --qemu ]; then
			echo "$usage" >&2
			exit 2
		fi
		link=
		if [ "$1" = --static ]; then
			link=-static
		fi
		;;
	--tools|--sysroot|--out)
		if [ "$mode" != --qemu ] || [ $# -lt 2 ]; then
			echo "$usage" >&2
			exit 2
		fi
		case $1 in
		--tools) tools=$2 ;;
		--sysroot) sysroot=$2 ;;
		--out) outdir=$2 ;;
		esac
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

# The language of the suite, the directory of its programs and the prefix of
# their last lines: -std=c89 for c90, -std=c11 over the programs of tests/c17
# for c11, -std=NAME over the programs of tests/NAME for the others.
case $suite in
c90) standard=c89 program_suite=c90 ;;
c11) standard=c11 program_suite=c17 ;;
c99|c17|c23) standard=$suite program_suite=$suite ;;
*)
	echo "$usage" >&2
	exit 2
	;;
esac

# Finds the tools: ccrun of the host build for the interpreter; the cross
# cc, the sysroot, the output directory and the guest's runner for QEMU.
if [ "$mode" = --interp ]; then
	ccrun=${ZCC_HOST_BIN:-$tree/build/ws425-host/bin}/ccrun
	if [ ! -x "$ccrun" ]; then
		echo "run-c90: no ccrun at $ccrun (run tests/run-host.sh all first)" >&2
		exit 2
	fi
else
	case $target in
	x86_64|arm64|riscv64) ;;
	*)
		echo "$usage" >&2
		exit 2
		;;
	esac
	if [ -z "$tools" ] || [ -z "$sysroot" ] || [ -z "$outdir" ]; then
		echo "$usage" >&2
		exit 2
	fi
	if [ ! -x "$tools/cc" ]; then
		echo "run-c90: no cc in $tools" >&2
		exit 2
	fi
	if [ ! -d "$sysroot" ]; then
		echo "run-c90: no sysroot $sysroot" >&2
		exit 2
	fi
	if [ -z "${ZCC_GUEST_RUN:-}" ]; then
		echo "run-c90: the --qemu mode needs ZCC_GUEST_RUN" >&2
		exit 2
	fi
	mkdir -p "$outdir/bin" "$outdir/log"
fi

# The programs the c11 suite leaves out: they check a value C17 alone defines.
suite_excluded=
if [ "$suite" = c11 ]; then
	suite_excluded=" c17-6-10-8-predefined "
fi

suite_dir=$script_dir/$program_suite
multi_list=$suite_dir/multi.list
guest_list=$suite_dir/qemu.list

# Lists the programs to run: the names given, or every program of the suite with one translation unit.
names_given=$names
if [ -z "$names" ]; then
	for file in "$suite_dir"/*.c; do
		name=$(basename "$file" .c)
		case $name in
		*-a|*-b) continue ;;
		esac
		case "$suite_excluded" in
		*" $name "*) continue ;;
		esac
		# The first unit of a program of multi.list may be NAME.c; the program is listed once, below.
		if [ -f "$multi_list" ] && grep -qx "$name" "$multi_list"; then
			continue
		fi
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
guest_only=

# Prints the arguments a program is run with: the ones the program's own
# comment names (c90-5-1-2-2-main checks "one" and "two" in argv).
program_arguments() {
	case $1 in
	c90-5-1-2-2-main) echo "one two" ;;
	esac
}

# Builds one program of the suite with the cross cc and runs it in the
# guest; leaves the output in OUT/log/NAME.out and sets status.
run_in_guest() {
	guest_name=$1
	guest_sources=$suite_dir/$guest_name.c
	if [ $is_multi -eq 1 ]; then
		guest_sources=$(ls "$suite_dir/$guest_name"-*.c)
		if [ ! -f "$suite_dir/$guest_name-a.c" ]; then
			guest_sources="$suite_dir/$guest_name.c $guest_sources"
		fi
	fi
	guest_binary=$outdir/bin/$guest_name
	guest_log=$outdir/log/$guest_name
	if ! timeout 120 "$tools/cc" -std=$standard $link $optimize --target "$target" --sysroot "$sysroot" \
		-o "$guest_binary" $guest_sources > "$guest_log.build" 2>&1; then
		echo "run-c90: $guest_name: build failed" > "$guest_log.out"
		cat "$guest_log.build" >> "$guest_log.out"
		status=none
		return
	fi
	timeout "${ZCC_GUEST_TIMEOUT:-120}" "$ZCC_GUEST_RUN" "$target" "$guest_binary" $(program_arguments "$guest_name") > "$guest_log.out" 2> "$guest_log.err"
	status=$?
}

for name in $names; do
	# A program with two or more translation units runs only in the QEMU mode.
	is_multi=0
	if [ -f "$multi_list" ]; then
		for multi in $(cat "$multi_list"); do
			if [ "$multi" = "$name" ]; then
				is_multi=1
			fi
		done
	fi
	if [ $is_multi -eq 1 ] && [ "$mode" = --interp ]; then
		skipped="$skipped $name"
		continue
	fi
	# A program of qemu.list runs only in the QEMU mode (on a guest or the real machine).
	if [ "$mode" = --interp ] && [ -f "$guest_list" ] && grep -qx "$name" "$guest_list"; then
		guest_only="$guest_only $name"
		continue
	fi

	total=$((total + 1))
	source=$suite_dir/$name.c
	if [ $is_multi -eq 1 ] && [ -f "$suite_dir/$name-a.c" ]; then
		source=$suite_dir/$name-a.c
	fi
	if [ ! -f "$source" ]; then
		echo "run-c90: no program $name"
		failed="$failed $name"
		continue
	fi

	bad=0
	if [ "$mode" = --interp ]; then
		# Runs the program in the interpreter with the tree's headers as system headers.
		timeout 60 "$ccrun" -std=$standard -nostdinc -isystem "$tree/include/libc" -isystem "$tree/include" \
			$optimize --target "$target" "$source" > "$work/$name.out" 2> "$work/$name.err"
		status=$?

		# The last line is ccrun's, the line before it the program's own.
		output=$work/$name.out
		errors=$work/$name.err
		last=$(tail -n 1 "$output")
		summary=$(tail -n 2 "$output" | head -n 1)
		if [ "$last" != "ccrun: exit 0" ]; then
			bad=1
		fi
	else
		# Builds the program and runs it in the guest; the last line is the program's own.
		run_in_guest "$name"
		output=$outdir/log/$name.out
		errors=$outdir/log/$name.err
		last=$(tail -n 1 "$output")
		summary=$last
	fi
	if [ "$status" != 0 ]; then
		bad=1
	fi
	case $summary in
	"$program_suite: $name PASS "*) ;;
	*) bad=1 ;;
	esac
	if grep -q '^not ok' "$output"; then
		bad=1
	fi

	if [ $bad -eq 0 ]; then
		passed=$((passed + 1))
	else
		failed="$failed $name"
		echo "run-c90: $name failed (status $status): $last"
		grep '^not ok' "$output" | head -n 5
		head -n 3 "$errors" 2>/dev/null
	fi
done

if [ -n "$skipped" ]; then
	echo "run-c90: left for QEMU (two or more units):$skipped"
fi
if [ -n "$guest_only" ]; then
	echo "run-c90: left for QEMU (qemu.list):$guest_only"
fi

if [ -n "$suite_excluded" ] && [ -z "$names_given" ]; then
	echo "run-c90: left out of $suite (check a C17-only value):$suite_excluded"
fi

# The summary line.
if [ -z "$failed" ] && [ $total -gt 0 ]; then
	echo "run-c90: PASS $passed/$total"
	exit 0
fi

echo "run-c90: FAIL$failed"
exit 1
