#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Compares the output of two host builds of cc over the compiler's own
# sources and the C conformance suites, and checks the library's fatal
# ending paths and an out-of-memory compilation.  Every case runs OLDDIR/cc
# and NEWDIR/cc with the same options and compares the exit status, stdout,
# stderr and, on exit 0, the output bytes.  The last line is
# "compare-cc: PASS (N compared, M refused alike)" or
# "compare-cc: FAIL (D different)".
#
# usage: compare-cc.sh OLDDIR NEWDIR SYSROOT OUTDIR quick|full
#

set -u

usage="usage: compare-cc.sh OLDDIR NEWDIR SYSROOT OUTDIR quick|full"

script_dir=$(cd "$(dirname "$0")" && pwd)
cc_dir=$(cd "$script_dir/.." && pwd)

# Suppresses core files for every process this script starts.
ulimit -c 0

# Runs one source across every target, optimization level and output kind
# (the script calls itself so through xargs: --worker OLD NEW SYSROOT OUT MODE SOURCE).
if [ "${1:-}" = "--worker" ]; then
	olddir=$2
	newdir=$3
	sysroot=$4
	outdir=$5
	mode=$6
	source=$7

	cd "$cc_dir" || exit 1

	# Selects the language standard of the conformance suite, or cc's default.
	std_flag=
	case $source in
	tests/c90/*) std_flag=-std=c89 ;;
	tests/c99/*) std_flag=-std=c99 ;;
	tests/c17/*) std_flag=-std=c17 ;;
	tests/c23/*) std_flag=-std=c23 ;;
	esac

	# Gives this source its own scratch directory and result file.
	stem=$(printf '%s' "$source" | sed 's|/|__|g; s|\.c$||')
	work=$outdir/work/$stem
	result_file=$outdir/results/$stem.txt
	mkdir -p "$work" || exit 1
	: > "$result_file"

	# Compares OLD and NEW for one target, optimization level and output kind.
	run_case() {
		case_target=$1
		case_level=$2
		case_kind=$3

		set -- --target "$case_target" --sysroot "$sysroot" \
			-I. -Itests/c90 -Itests/c99 -Itests/c17 -Itests/c23
		if [ -n "$std_flag" ]; then
			set -- "$@" "$std_flag"
		fi
		if [ "$case_level" != "-" ]; then
			set -- "$@" "$case_level"
		fi
		set -- "$@" "$case_kind"

		: > "$work/old.out"
		"$olddir/cc" "$@" -o "$work/old.out" "$source" > "$work/old.stdout" 2> "$work/old.stderr"
		old_rc=$?

		: > "$work/new.out"
		"$newdir/cc" "$@" -o "$work/new.out" "$source" > "$work/new.stdout" 2> "$work/new.stderr"
		new_rc=$?

		why=
		if [ "$old_rc" -ne "$new_rc" ]; then
			why="status($old_rc!=$new_rc)"
		fi
		if ! cmp -s "$work/old.stdout" "$work/new.stdout"; then
			why="${why:+$why,}stdout"
		fi
		if ! cmp -s "$work/old.stderr" "$work/new.stderr"; then
			why="${why:+$why,}stderr"
		fi
		if [ "$old_rc" -eq 0 ] && [ "$new_rc" -eq 0 ]; then
			if ! cmp -s "$work/old.out" "$work/new.out"; then
				why="${why:+$why,}output"
			fi
		fi

		if [ -n "$why" ]; then
			echo "DIFF $source $case_target $case_level $case_kind $why" >> "$result_file"
			level_tag=$(printf '%s' "$case_level" | tr -d '-')
			[ -n "$level_tag" ] || level_tag=none
			kind_tag=$(printf '%s' "$case_kind" | tr -d '-')
			diff_dir=$outdir/diff/${stem}.${case_target}.${level_tag}.${kind_tag}
			mkdir -p "$diff_dir"
			printf 'old=%d\nnew=%d\n' "$old_rc" "$new_rc" > "$diff_dir/status.txt"
			cp "$work/old.stdout" "$diff_dir/old.stdout"
			cp "$work/new.stdout" "$diff_dir/new.stdout"
			cp "$work/old.stderr" "$diff_dir/old.stderr"
			cp "$work/new.stderr" "$diff_dir/new.stderr"
			cp "$work/old.out" "$diff_dir/old.out"
			cp "$work/new.out" "$diff_dir/new.out"
		elif [ "$old_rc" -ne 0 ]; then
			echo "REFUSED $source $case_target $case_level $case_kind" >> "$result_file"
		else
			echo "OK $source $case_target $case_level $case_kind" >> "$result_file"
		fi
	}

	if [ "$mode" = "quick" ]; then
		for target in x86_64 arm64 riscv64; do
			for level in -O0 -O2; do
				run_case "$target" "$level" -S
			done
		done
	else
		for target in x86_64 arm64 riscv64 i386 ppc32 ppc64 m68k; do
			for level in -O0 -O1 -O2 -Os; do
				run_case "$target" "$level" -S
				run_case "$target" "$level" -c
			done
			run_case "$target" - -E
		done
	fi
	exit 0
fi

# Refuses a call without the five arguments or with an unknown mode.
if [ $# -ne 5 ]; then
	echo "$usage" >&2
	exit 2
fi

olddir=$1
newdir=$2
sysroot=$3
outdir=$4
mode=$5

case $mode in
quick)
	targets="x86_64 arm64 riscv64"
	cases_per_source=6
	;;
full)
	targets="x86_64 arm64 riscv64 i386 ppc32 ppc64 m68k"
	cases_per_source=63
	;;
*)
	echo "$usage" >&2
	exit 2
	;;
esac

# Resolves existing input directories to absolute paths.
if [ ! -d "$olddir" ]; then
	echo "compare-cc: no OLDDIR $olddir" >&2
	exit 2
fi
olddir=$(cd "$olddir" && pwd)

if [ ! -d "$newdir" ]; then
	echo "compare-cc: no NEWDIR $newdir" >&2
	exit 2
fi
newdir=$(cd "$newdir" && pwd)

if [ ! -d "$sysroot/usr/include" ]; then
	echo "compare-cc: no SYSROOT headers in $sysroot/usr/include" >&2
	exit 2
fi
sysroot=$(cd "$sysroot" && pwd)

# Checks both cc binaries and both archives (OLDDIR may hold the older name).
if [ ! -x "$olddir/cc" ]; then
	echo "compare-cc: no cc in $olddir" >&2
	exit 2
fi
if [ ! -x "$newdir/cc" ]; then
	echo "compare-cc: no cc in $newdir" >&2
	exit 2
fi

old_archive=$olddir/libcctools.a
if [ ! -f "$old_archive" ] && [ -f "$olddir/libzcc.a" ]; then
	old_archive=$olddir/libzcc.a
fi
if [ ! -f "$old_archive" ]; then
	echo "compare-cc: no libcctools.a or libzcc.a in $olddir" >&2
	exit 2
fi

new_archive=$newdir/libcctools.a
if [ ! -f "$new_archive" ]; then
	echo "compare-cc: no libcctools.a in $newdir" >&2
	exit 2
fi

# Makes OUTDIR absolute and refuses one that already holds earlier results.
case $outdir in
/*) ;;
*) outdir=$(pwd)/$outdir ;;
esac

if [ -e "$outdir" ] && [ ! -d "$outdir" ]; then
	echo "compare-cc: OUTDIR is not a directory: $outdir" >&2
	exit 2
fi
if [ -e "$outdir/results.txt" ] || [ -e "$outdir/results" ] || [ -e "$outdir/work" ] || [ -e "$outdir/diff" ] || [ -e "$outdir/ending" ]; then
	echo "compare-cc: OUTDIR already holds results: $outdir" >&2
	exit 2
fi

mkdir -p "$outdir/work" "$outdir/results" "$outdir/diff" "$outdir/ending" || exit 1

# Works in the compiler's directory with a fixed timestamp for __DATE__ and __TIME__.
cd "$cc_dir" || exit 1
SOURCE_DATE_EPOCH=1
export SOURCE_DATE_EPOCH

# Collects the compiler's own sources and the four C conformance suites from the manifest.
sources_file=$outdir/sources.txt
{
	grep '\.c$' "$script_dir/manifest.txt" | grep -v '^tests/'
	grep '^tests/c90/[^/]*\.c$' "$script_dir/manifest.txt"
	grep '^tests/c99/[^/]*\.c$' "$script_dir/manifest.txt"
	grep '^tests/c17/[^/]*\.c$' "$script_dir/manifest.txt"
	grep '^tests/c23/[^/]*\.c$' "$script_dir/manifest.txt"
} > "$sources_file"

source_count=$(wc -l < "$sources_file" | tr -d ' ')
if [ "$source_count" -eq 0 ]; then
	echo "compare-cc: no sources found in manifest" >&2
	exit 1
fi

# Runs the per-source comparisons with four workers in parallel.
xargs -P 4 -n 1 sh "$script_dir/compare-cc.sh" --worker "$olddir" "$newdir" "$sysroot" "$outdir" "$mode" < "$sources_file"
if [ $? -ne 0 ]; then
	echo "compare-cc: worker failed" >&2
	echo "compare-cc: FAIL (1 different)"
	exit 1
fi

# Collects the compile results in source order into one file.
results_file=$outdir/results.txt
: > "$results_file"
while IFS= read -r source; do
	stem=$(printf '%s' "$source" | sed 's|/|__|g; s|\.c$||')
	cat "$outdir/results/$stem.txt" >> "$results_file"
done < "$sources_file"

# Links ending.c against each build's archive with the host compiler.
host_cc=gcc
if ! command -v gcc > /dev/null 2>&1; then
	host_cc=cc
fi
host_flags="-std=c89 -pedantic -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -O1 -I ."

if ! $host_cc $host_flags -o "$outdir/ending/ending-old" "$script_dir/ending.c" "$old_archive" > "$outdir/ending/build-old.log" 2>&1; then
	echo "compare-cc: failed to link ending.c with $old_archive" >&2
	cat "$outdir/ending/build-old.log" >&2
	echo "compare-cc: FAIL (1 different)"
	exit 1
fi
if ! $host_cc $host_flags -o "$outdir/ending/ending-new" "$script_dir/ending.c" "$new_archive" > "$outdir/ending/build-new.log" 2>&1; then
	echo "compare-cc: failed to link ending.c with $new_archive" >&2
	cat "$outdir/ending/build-new.log" >&2
	echo "compare-cc: FAIL (1 different)"
	exit 1
fi

# Compares one fatal ending case and checks its expected termination and message.
judge_ending() {
	end_name=$1
	end_expect=$2
	end_err=$3
	ework=$4
	old_rc=$5
	new_rc=$6

	why=
	if [ "$old_rc" -ne "$new_rc" ]; then
		why="status($old_rc!=$new_rc)"
	fi
	if ! cmp -s "$ework/old.stdout" "$ework/new.stdout"; then
		why="${why:+$why,}stdout"
	fi
	if ! cmp -s "$ework/old.stderr" "$ework/new.stderr"; then
		why="${why:+$why,}stderr"
	fi

	if [ "$end_expect" = "abort" ]; then
		old_sig=
		if [ "$old_rc" -gt 128 ]; then
			old_sig=$(kill -l "$old_rc" 2> /dev/null || true)
		fi
		case $old_sig in
		ABRT|SIGABRT) ;;
		*) why="${why:+$why,}expected-abort(old=$old_rc)" ;;
		esac
	else
		if [ "$old_rc" -ne 2 ]; then
			why="${why:+$why,}expected-status2(old=$old_rc)"
		fi
	fi

	printf '%s\n' "$end_err" > "$ework/expect.stderr"
	if ! cmp -s "$ework/old.stderr" "$ework/expect.stderr"; then
		why="${why:+$why,}expected-stderr"
	fi
	if [ -s "$ework/old.stdout" ]; then
		why="${why:+$why,}unexpected-stdout"
	fi

	if [ -n "$why" ]; then
		echo "DIFF ending $end_name - - $why" >> "$results_file"
		diff_dir=$outdir/diff/ending.$end_name
		mkdir -p "$diff_dir"
		printf 'old=%d\nnew=%d\n' "$old_rc" "$new_rc" > "$diff_dir/status.txt"
		cp "$ework/old.stdout" "$diff_dir/old.stdout"
		cp "$ework/new.stdout" "$diff_dir/new.stdout"
		cp "$ework/old.stderr" "$diff_dir/old.stderr"
		cp "$ework/new.stderr" "$diff_dir/new.stderr"
	else
		echo "OK ending $end_name - -" >> "$results_file"
	fi
}

# Runs the three library ending paths: internal, memory and length.
run_ending_binary() {
	end_name=$1
	end_expect=$2
	end_err=$3
	ework=$outdir/ending/run-$end_name
	mkdir -p "$ework"

	( ( exec "$outdir/ending/ending-old" "$end_name" > "$ework/old.stdout" 2> "$ework/old.stderr" ); exit $? ) 2> /dev/null
	old_rc=$?
	( ( exec "$outdir/ending/ending-new" "$end_name" > "$ework/new.stdout" 2> "$ework/new.stderr" ); exit $? ) 2> /dev/null
	new_rc=$?

	judge_ending "$end_name" "$end_expect" "$end_err" "$ework" "$old_rc" "$new_rc"
}

run_ending_binary internal abort "cc: internal error: ending.c:7: asked for"
run_ending_binary memory exit2 "cc: out of memory"
run_ending_binary length exit2 "cc: out of memory"

# Runs an out-of-memory compilation under a virtual memory cap.
oom_work=$outdir/ending/run-oom
mkdir -p "$oom_work"
oom_c=$outdir/ending/oom.c
{
	echo "int oom_test(int *p, int x) {"
	echo "int s = 0;"
	awk 'BEGIN { for (i = 0; i < 3000; i++) printf "if(p[%d]>x)s+=p[%d];\n", i, i }'
	echo "return s;"
	echo "}"
} > "$oom_c"

: > "$oom_work/old.out"
( (
	ulimit -c 0
	ulimit -v 80000
	exec "$olddir/cc" --target x86_64 --sysroot "$sysroot" -O2 -S -o "$oom_work/old.out" "$oom_c" > "$oom_work/old.stdout" 2> "$oom_work/old.stderr"
); exit $? ) 2> /dev/null
old_rc=$?

: > "$oom_work/new.out"
( (
	ulimit -c 0
	ulimit -v 80000
	exec "$newdir/cc" --target x86_64 --sysroot "$sysroot" -O2 -S -o "$oom_work/new.out" "$oom_c" > "$oom_work/new.stdout" 2> "$oom_work/new.stderr"
); exit $? ) 2> /dev/null
new_rc=$?

judge_ending oom exit2 "cc: out of memory" "$oom_work" "$old_rc" "$new_rc"

# Fails any target whose sources were all refused.
for target in $targets; do
	ok_for_target=$(awk -v t="$target" '$1 == "OK" && $2 != "ending" && $3 == t { n++ } END { print n + 0 }' "$results_file")
	if [ "$ok_for_target" -eq 0 ]; then
		echo "DIFF all $target - - all sources refused" >> "$results_file"
	fi
done

# Prints every differing case to stdout.
grep '^DIFF ' "$results_file" || true

# Counts outcomes and verifies that every expected case ran.
compile_expected=$((source_count * cases_per_source))
ending_count=4
total_expected=$((compile_expected + ending_count))
diff_count=$(awk '$1 == "DIFF" { n++ } END { print n + 0 }' "$results_file")
refused_count=$(awk '$1 == "REFUSED" { n++ } END { print n + 0 }' "$results_file")
ok_count=$(awk '$1 == "OK" { n++ } END { print n + 0 }' "$results_file")
compared_count=$((ok_count + refused_count))

if [ "$diff_count" -eq 0 ] && [ "$compared_count" -ne "$total_expected" ]; then
	echo "compare-cc: expected $total_expected results, got $compared_count" >&2
	echo "compare-cc: FAIL (1 different)"
	exit 1
fi

# Lists any source refused alike on one or more targets before the summary line.
refused_sources=$(awk '$1 == "REFUSED" { print $2 }' "$results_file" | LC_ALL=C sort -u | tr '\n' ' ' | sed 's/ $//')
if [ -n "$refused_sources" ]; then
	echo "compare-cc: refused sources: $refused_sources"
fi

# Reports the final verdict.
if [ "$diff_count" -ne 0 ]; then
	echo "compare-cc: FAIL ($diff_count different)"
	exit 1
fi
echo "compare-cc: PASS ($compared_count compared, $refused_count refused alike)"
exit 0
