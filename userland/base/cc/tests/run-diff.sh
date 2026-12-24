#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Runs the programs gen-expr writes for each seed in every mode and checks
# that their checksum line and exit status agree.  The last line is
# "run-diff: PASS <seeds>" or "run-diff: FAIL <seeds>".
#
# usage: sh run-diff.sh --seeds A-B [--size N] --modes interp-O0,interp-O1[,host-O2,clang-O1,qemu-ARCH-O0,...] --out DIR [--tools DIR --sysroot DIR]
#
# A mode is one of:
#
#   host-O0, host-O1, host-O2, host-Os: the program is compiled to an x86_64
#     object by the cc in --tools DIR, linked with the host's C library by the
#     host's C compiler (ZCC_HOST_CC, or cc) and run on the host, which must
#     be x86_64.
#
#   clang-O0, clang-O1, clang-O2, clang-Os: the program is built by clang
#     (ZCC_CLANG, or clang) for the host and run there, as a reference that
#     shares no code with cc.
#
#   interp-O0, interp-O1 (optionally with a target, interp-O1-arm64): the
#     program runs in the IR interpreter through ccrun, with or without the
#     -O1 pass.  The result is what ccrun reports: the program's output and
#     the status of its last line "ccrun: exit N".
#
#   qemu-ARCH-O0, qemu-ARCH-O1: the program is built with the tools'
#     cc in --tools DIR for ARCH (x86_64, arm64 or riscv64), statically
#     against the libraries of --sysroot DIR, and run in a guest.  The guest run is the program named by the environment
#     variable ZCC_GUEST_RUN, called as "$ZCC_GUEST_RUN ARCH BINARY"; its
#     standard output is the program's output and its exit status is the
#     program's.
#
# The tools gen-expr and ccrun are taken from the directory named by the
# environment variable ZCC_HOST_BIN, or build/ws425-host/bin.  Every mode of
# a seed must give the same output and the same status, and the output must
# be one line of decimal digits (the checksum).  Each seed is worked on in
# DIR/work; the files of a seed on which the modes differ (or any mode
# failed) are copied to DIR/fail-SEED.
#

set -u

script_dir=$(cd "$(dirname "$0")" && pwd)
tree=$(cd "$script_dir/../../../.." && pwd)

usage="usage: sh run-diff.sh --seeds A-B [--size N] --modes interp-O0,interp-O1[,host-O2,clang-O1,qemu-ARCH-O0,...] --out DIR [--tools DIR --sysroot DIR]"

# Refuses a call without arguments with the usage line.
if [ $# -eq 0 ]; then
	echo "$usage" >&2
	exit 2
fi

seeds=
size=3
modes=
outdir=
tools=
sysroot=

# Reads the options.
while [ $# -gt 0 ]; do
	case $1 in
	--seeds) seeds=${2:-}; shift 2 ;;
	--size) size=${2:-}; shift 2 ;;
	--modes) modes=${2:-}; shift 2 ;;
	--out) outdir=${2:-}; shift 2 ;;
	--tools) tools=${2:-}; shift 2 ;;
	--sysroot) sysroot=${2:-}; shift 2 ;;
	*) echo "$usage" >&2; exit 2 ;;
	esac
done

# Requires the seed range, the modes and the output directory.
if [ -z "$seeds" ] || [ -z "$modes" ] || [ -z "$outdir" ]; then
	echo "$usage" >&2
	exit 2
fi

# Reads the seed range A-B, or a single seed A.
first=${seeds%%-*}
last=${seeds##*-}
case $first$last in
*[!0-9]*|'')
	echo "run-diff: bad seed range $seeds" >&2
	exit 2
	;;
esac
if [ "$first" -gt "$last" ]; then
	echo "run-diff: bad seed range $seeds" >&2
	exit 2
fi
case $size in
*[!0-9]*|'')
	echo "run-diff: bad size $size" >&2
	exit 2
	;;
esac

bin=${ZCC_HOST_BIN:-$tree/build/ws425-host/bin}
limit=${ZCC_DIFF_TIMEOUT:-60}

# Checks every mode, and the tools the modes need.
mode_list=$(echo "$modes" | tr ',' ' ')
for mode in $mode_list; do
	case $mode in
	interp-O0|interp-O1|interp-O0-*|interp-O1-*)
		if [ ! -x "$bin/ccrun" ]; then
			echo "run-diff: no ccrun in $bin" >&2
			exit 2
		fi
		;;
	host-O0|host-O1|host-O2|host-Os)
		if [ -z "$tools" ] || [ ! -x "$tools/cc" ]; then
			echo "run-diff: mode $mode needs --tools DIR with a cc" >&2
			exit 2
		fi
		;;
	clang-O0|clang-O1|clang-O2|clang-Os)
		;;
	qemu-*-O0|qemu-*-O1)
		if [ -z "$tools" ] || [ ! -x "$tools/cc" ]; then
			echo "run-diff: mode $mode needs --tools DIR with a cc" >&2
			exit 2
		fi
		if [ -z "$sysroot" ] || [ ! -d "$sysroot" ]; then
			echo "run-diff: mode $mode needs --sysroot DIR" >&2
			exit 2
		fi
		if [ -z "${ZCC_GUEST_RUN:-}" ]; then
			echo "run-diff: mode $mode needs ZCC_GUEST_RUN" >&2
			exit 2
		fi
		;;
	*)
		echo "run-diff: unknown mode $mode" >&2
		exit 2
		;;
	esac
done
if [ ! -x "$bin/gen-expr" ]; then
	echo "run-diff: no gen-expr in $bin" >&2
	exit 2
fi

work=$outdir/work
mkdir -p "$work"

# Runs a program built for the host and writes its output and status.
run_built() {
	timeout "$limit" "$1" > "$2" 2>&1
	code=$?
	echo "status $code" >> "$2"
}

# Runs one program in one mode and writes the result to the result file:
# the program's output, then a last line "status N" (or "status none" when
# the mode could not run it).
run_mode() {
	run_program=$1
	run_mode_name=$2
	run_result=$3
	run_raw=$work/raw-$run_mode_name

	case $run_mode_name in
	interp-*)
		level=${run_mode_name#interp-}
		target=x86_64
		case $level in
		*-*)
			target=${level#*-}
			level=${level%%-*}
			;;
		esac
		timeout "$limit" "$bin/ccrun" -$level -std=c89 -nostdinc --target "$target" "$run_program" > "$run_raw" 2>&1
		# Takes the last line "ccrun: exit N" as the status and the lines before it as the output.
		last_line=$(tail -n 1 "$run_raw")
		case $last_line in
		"ccrun: exit "*)
			code=${last_line#ccrun: exit }
			sed '$d' "$run_raw" > "$run_result"
			echo "status $code" >> "$run_result"
			;;
		*)
			cp "$run_raw" "$run_result"
			echo "status none" >> "$run_result"
			;;
		esac
		;;
	host-*)
		level=${run_mode_name#host-}
		if timeout "$limit" "$tools/cc" -std=c89 -$level -nostdinc --target x86_64 --sysroot "${sysroot:-/}" -c -o "$work/obj-$run_mode_name.o" "$run_program" > "$run_raw" 2>&1 &&
		   timeout "$limit" "${ZCC_HOST_CC:-cc}" -no-pie -o "$work/prog-$run_mode_name" "$work/obj-$run_mode_name.o" >> "$run_raw" 2>&1; then
			run_built "$work/prog-$run_mode_name" "$run_result"
		else
			cp "$run_raw" "$run_result"
			echo "status none" >> "$run_result"
		fi
		;;
	clang-*)
		level=${run_mode_name#clang-}
		if timeout "$limit" "${ZCC_CLANG:-clang}" -std=c89 -$level -w -o "$work/prog-$run_mode_name" "$run_program" > "$run_raw" 2>&1; then
			run_built "$work/prog-$run_mode_name" "$run_result"
		else
			cp "$run_raw" "$run_result"
			echo "status none" >> "$run_result"
		fi
		;;
	qemu-*)
		rest=${run_mode_name#qemu-}
		level=${rest##*-}
		arch=${rest%-*}
		if timeout "$limit" "$tools/cc" -std=c89 -$level -static --target "$arch" --sysroot "$sysroot" -o "$work/prog-$run_mode_name" "$run_program" > "$run_raw" 2>&1; then
			timeout "$limit" "$ZCC_GUEST_RUN" "$arch" "$work/prog-$run_mode_name" > "$run_result" 2>&1
			code=$?
			echo "status $code" >> "$run_result"
		else
			cp "$run_raw" "$run_result"
			echo "status none" >> "$run_result"
		fi
		;;
	esac
}

failed=
passed=0
seed=$first

# Works on each seed: generates the program, runs every mode and compares.
while [ "$seed" -le "$last" ]; do
	program=$work/prog.c
	"$bin/gen-expr" "$seed" "$size" > "$program"
	bad=0
	reference=

	# Runs each mode and compares its result with the first mode's.
	for mode in $mode_list; do
		result=$work/result-$mode
		run_mode "$program" "$mode" "$result"

		# Requires a status, and an output of one line of decimal digits before it.
		lines=$(wc -l < "$result" | tr -d ' ')
		checksum=$(head -n 1 "$result")
		case $checksum in
		*[!0-9]*|'') bad=1 ;;
		esac
		if [ "$lines" -ne 2 ]; then
			bad=1
		fi
		if grep -q '^status none$' "$result"; then
			bad=1
		fi

		# Compares with the first mode's result.
		if [ -z "$reference" ]; then
			reference=$result
		elif ! cmp -s "$reference" "$result"; then
			bad=1
		fi
	done

	# Keeps the files of a seed that failed, and counts the seed.
	if [ $bad -ne 0 ]; then
		mkdir -p "$outdir/fail-$seed"
		cp "$program" "$outdir/fail-$seed/prog.c"
		for mode in $mode_list; do
			cp "$work/result-$mode" "$outdir/fail-$seed/result-$mode"
			cp "$work/raw-$mode" "$outdir/fail-$seed/raw-$mode" 2>/dev/null
		done
		failed="$failed $seed"
	else
		passed=$((passed + 1))
	fi
	seed=$((seed + 1))
done

# Reports the result in the last line.
if [ -n "$failed" ]; then
	echo "run-diff: FAIL$failed"
	exit 1
fi
echo "run-diff: PASS $passed"
exit 0
