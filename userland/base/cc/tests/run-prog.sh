#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Compares the programs gen-prog writes, built by the host's clang, with the
# same programs built by zcc and linked with the host's C library.
#
# usage: sh run-prog.sh --seeds A-B --zcc PATH --out DIR [--levels O1,O2,...]
#                       [--zcc-flags "FLAGS"] [--sanitize] [--jobs N]
#                       [--timeout SEC] [--link CMD] [--run CMD]
#                       [-- GEN-OPTIONS]
#
# For each seed: clang -O0 gives the reference output; clang -O2 (and, with
# --sanitize, clang with the address and undefined behaviour sanitizers) must
# give the same, or the program itself is wrong ("generator").  Then each
# zcc level compiles the program (-nostdinc -std=c99 -c, plus FLAGS), clang
# links it, and its output and exit status must equal the reference's.
# GEN-OPTIONS go to gen-prog (for example --no-float).
#
# For another target, FLAGS names it for zcc, --link gives the command that
# links zcc's objects (clang by default) and --run the command that runs the
# program so linked (none by default), for example:
#   --zcc-flags --target=riscv64 --link "riscv64-linux-gnu-gcc -static"
#   --run qemu-riscv64
# The reference programs are still built and run for the host, so this holds
# only for a target whose types have the host's sizes and signedness.
#
# DIR/fail-SEED receives the program and the outputs of a seed that failed;
# DIR/stats.txt the number of statements of each kind over all seeds.
# Nothing is removed.  The last line is "run-prog: PASS <seeds>" or
# "run-prog: FAIL <seed:reason>...".  The exit status is 0, 1 for a failed
# seed, and 2 for a wrong call.
#

set -u

usage="usage: sh run-prog.sh --seeds A-B --zcc PATH --out DIR [--levels O1,...] [--zcc-flags FLAGS] [--sanitize] [--jobs N] [--timeout SEC] [--link CMD] [--run CMD] [-- GEN-OPTIONS]"

script_dir=$(cd "$(dirname "$0")" && pwd)

seeds=
zcc=
out=
levels=O1
zcc_flags=
sanitize=0
jobs=4
limit=60
link_command=clang
run_command=

# Reads the options up to "--"; what follows goes to gen-prog.
while [ $# -gt 0 ]; do
	case $1 in
	--sanitize)
		sanitize=1
		shift
		continue
		;;
	--)
		shift
		break
		;;
	esac
	if [ $# -lt 2 ]; then
		echo "$usage" >&2
		exit 2
	fi
	case $1 in
	--seeds) seeds=$2 ;;
	--zcc) zcc=$2 ;;
	--out) out=$2 ;;
	--levels) levels=$2 ;;
	--zcc-flags) zcc_flags=$2 ;;
	--jobs) jobs=$2 ;;
	--timeout) limit=$2 ;;
	--link) link_command=$2 ;;
	--run) run_command=$2 ;;
	*)
		echo "$usage" >&2
		exit 2
		;;
	esac
	shift 2
done
gen_options="$*"

# Requires the seeds, the compiler and the output directory.
if [ -z "$seeds" ] || [ -z "$zcc" ] || [ -z "$out" ]; then
	echo "$usage" >&2
	exit 2
fi
if [ ! -x "$zcc" ]; then
	echo "run-prog: no compiler at $zcc" >&2
	exit 2
fi
first=${seeds%%-*}
last=${seeds##*-}
case $first$last$jobs in
'' | *[!0-9]*)
	echo "run-prog: bad seed range or job count" >&2
	exit 2
	;;
esac
if [ "$first" -gt "$last" ] || [ "$jobs" -lt 1 ] || [ "$jobs" -gt 4 ]; then
	echo "run-prog: bad seed range or job count (1 to 4 jobs)" >&2
	exit 2
fi

# Builds the generator with the host compiler.
mkdir -p "$out/bin"
if ! cc -std=c89 -pedantic -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -O1 -o "$out/bin/gen-prog" "$script_dir/gen-prog.c"; then
	echo "run-prog: FAIL (build of gen-prog)"
	exit 1
fi

# Runs a binary and writes its output and exit status to a result file.  The
# words after the two files are the command that runs the binary, if any.
run_binary() {
	binary=$1
	result=$2
	shift 2
	timeout "$limit" "$@" "$binary" > "$result" 2>&1
	echo "status $?" >> "$result"
}

# Copies the files of a failed seed and records why.
keep_failure() {
	mkdir -p "$out/fail-$1"
	cp "$work/prog.c" "$out/fail-$1/prog.c"
	for kept in "$work"/*.out "$work"/*.log; do
		if [ -f "$kept" ]; then
			cp "$kept" "$out/fail-$1/"
		fi
	done
	echo "$1:$2" >> "$work/failed"
}

# Works on one seed in the directory of the worker.
check_seed() {
	seed=$1
	"$out/bin/gen-prog" "$seed" --stats $gen_options > "$work/prog.c" 2> "$work/stats.one"
	cat "$work/stats.one" >> "$work/stats"

	# The reference output of clang -O0, then clang -O2 which must agree.
	if ! timeout "$limit" clang -std=c99 -w -O0 -o "$work/ref.bin" "$work/prog.c" > "$work/ref.log" 2>&1; then
		keep_failure "$seed" generator-build
		return
	fi
	run_binary "$work/ref.bin" "$work/ref.out"
	if ! grep -q '^status 0$' "$work/ref.out"; then
		keep_failure "$seed" generator-status
		return
	fi
	if ! timeout "$limit" clang -std=c99 -w -O2 -o "$work/clang2.bin" "$work/prog.c" > "$work/clang2.log" 2>&1; then
		keep_failure "$seed" generator-build
		return
	fi
	run_binary "$work/clang2.bin" "$work/clang2.out"
	if ! cmp -s "$work/ref.out" "$work/clang2.out"; then
		keep_failure "$seed" generator-O2
		return
	fi

	# The sanitizers must stay quiet and the output the same.
	if [ "$sanitize" -eq 1 ]; then
		if ! timeout "$limit" clang -std=c99 -w -O1 -g -fsanitize=undefined,address -fno-sanitize-recover=all -o "$work/san.bin" "$work/prog.c" > "$work/san.log" 2>&1; then
			keep_failure "$seed" sanitizer-build
			return
		fi
		run_binary "$work/san.bin" "$work/san.out"
		if ! cmp -s "$work/ref.out" "$work/san.out"; then
			keep_failure "$seed" sanitizer
			return
		fi
	fi

	# Every zcc level must give the reference output.
	for level in $(echo "$levels" | tr ',' ' '); do
		if ! timeout "$limit" "$zcc" -nostdinc -std=c99 -$level $zcc_flags -c -o "$work/zcc-$level.o" "$work/prog.c" > "$work/zcc-$level.log" 2>&1; then
			keep_failure "$seed" "zcc-$level-compile"
			return
		fi
		if ! timeout "$limit" $link_command -w -o "$work/zcc-$level.bin" "$work/zcc-$level.o" >> "$work/zcc-$level.log" 2>&1; then
			keep_failure "$seed" "zcc-$level-link"
			return
		fi
		run_binary "$work/zcc-$level.bin" "$work/zcc-$level.out" $run_command
		if ! cmp -s "$work/ref.out" "$work/zcc-$level.out"; then
			keep_failure "$seed" "zcc-$level-output"
			return
		fi
	done
}

# Worker number K takes every JOBS-th seed from the K-th.
worker=0
while [ "$worker" -lt "$jobs" ]; do
	mkdir -p "$out/work-$worker"
	: > "$out/work-$worker/failed"
	: > "$out/work-$worker/stats"
	(
		work=$out/work-$worker
		number=$((first + worker))
		while [ "$number" -le "$last" ]; do
			check_seed "$number"
			number=$((number + jobs))
		done
		echo done > "$work/done"
	) &
	worker=$((worker + 1))
done
wait

# Gathers the statistics and the failures of the workers.
failed=
worker=0
: > "$out/stats.all"
while [ "$worker" -lt "$jobs" ]; do
	cat "$out/work-$worker/stats" >> "$out/stats.all"
	for entry in $(cat "$out/work-$worker/failed"); do
		failed="$failed $entry"
	done
	worker=$((worker + 1))
done
awk '{ total[$1] += $2; if (!($1 in order)) { order[$1] = ++count; name[count] = $1 } }
	END { for (i = 1; i <= count; i++) print name[i], total[name[i]] }' "$out/stats.all" > "$out/stats.txt"
cat "$out/stats.txt"

# Reports the result in the last line.
if [ -n "$failed" ]; then
	echo "run-prog: FAIL$failed"
	exit 1
fi
echo "run-prog: PASS $((last - first + 1))"
exit 0
