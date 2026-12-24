#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Makes a gen-prog program that zcc gets wrong smaller, by leaving out one
# statement at a time while it stays wrong in the same way.
#
# usage: sh shrink-prog.sh --seed N --zcc PATH --out DIR [--level O1]
#                          [--zcc-flags "FLAGS"] [--timeout SEC] [-- GEN-OPTIONS]
#
# A candidate is judged as run-prog.sh judges it: clang -O0 and -O2 must
# agree (else the candidate is refused), and zcc's build fails either to
# compile or in its output.  DIR/reduced.c is the smallest program found,
# DIR/skip.txt the --skip list that makes it, DIR/reference.out and
# DIR/zcc.out the two outputs.  Nothing is removed.  The exit status is 0,
# 1 when the seed does not fail, and 2 for a wrong call.
#

set -u

usage="usage: sh shrink-prog.sh --seed N --zcc PATH --out DIR [--level O1] [--zcc-flags FLAGS] [--timeout SEC] [-- GEN-OPTIONS]"

script_dir=$(cd "$(dirname "$0")" && pwd)

seed=
zcc=
out=
level=O1
zcc_flags=
limit=60

# Reads the options up to "--"; what follows goes to gen-prog.
while [ $# -gt 0 ]; do
	if [ "$1" = -- ]; then
		shift
		break
	fi
	if [ $# -lt 2 ]; then
		echo "$usage" >&2
		exit 2
	fi
	case $1 in
	--seed) seed=$2 ;;
	--zcc) zcc=$2 ;;
	--out) out=$2 ;;
	--level) level=$2 ;;
	--zcc-flags) zcc_flags=$2 ;;
	--timeout) limit=$2 ;;
	*)
		echo "$usage" >&2
		exit 2
		;;
	esac
	shift 2
done
gen_options="$*"

# Requires the seed, the compiler and the output directory.
if [ -z "$seed" ] || [ -z "$zcc" ] || [ -z "$out" ]; then
	echo "$usage" >&2
	exit 2
fi
if [ ! -x "$zcc" ]; then
	echo "shrink-prog: no compiler at $zcc" >&2
	exit 2
fi

# Builds the generator with the host compiler.
mkdir -p "$out/bin" "$out/work"
if ! cc -std=c89 -pedantic -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -O1 -o "$out/bin/gen-prog" "$script_dir/gen-prog.c"; then
	echo "shrink-prog: build of gen-prog failed" >&2
	exit 2
fi
work=$out/work

# Writes the program that leaves out the list, to $work/prog.c.
generate() {
	if [ -z "$1" ]; then
		"$out/bin/gen-prog" "$seed" $gen_options > "$work/prog.c"
	else
		"$out/bin/gen-prog" "$seed" $gen_options --skip "$1" > "$work/prog.c"
	fi
}

# Says what becomes of the program in $work/prog.c: invalid, same, compile or output.
judge() {
	if ! timeout "$limit" clang -std=c99 -w -O0 -o "$work/ref.bin" "$work/prog.c" > "$work/ref.log" 2>&1; then
		echo invalid
		return
	fi
	timeout "$limit" "$work/ref.bin" > "$work/ref.out" 2>&1
	echo "status $?" >> "$work/ref.out"
	if ! grep -q '^status 0$' "$work/ref.out"; then
		echo invalid
		return
	fi
	if ! timeout "$limit" clang -std=c99 -w -O2 -o "$work/clang2.bin" "$work/prog.c" > "$work/clang2.log" 2>&1; then
		echo invalid
		return
	fi
	timeout "$limit" "$work/clang2.bin" > "$work/clang2.out" 2>&1
	echo "status $?" >> "$work/clang2.out"
	if ! cmp -s "$work/ref.out" "$work/clang2.out"; then
		echo invalid
		return
	fi
	if ! timeout "$limit" "$zcc" -nostdinc -std=c99 -$level $zcc_flags -c -o "$work/zcc.o" "$work/prog.c" > "$work/zcc.log" 2>&1; then
		echo compile
		return
	fi
	if ! timeout "$limit" clang -w -o "$work/zcc.bin" "$work/zcc.o" >> "$work/zcc.log" 2>&1; then
		echo compile
		return
	fi
	timeout "$limit" "$work/zcc.bin" > "$work/zcc.out" 2>&1
	echo "status $?" >> "$work/zcc.out"
	if ! cmp -s "$work/ref.out" "$work/zcc.out"; then
		echo output
		return
	fi
	echo same
}

# The whole program must fail, and the kind of failure is what is kept.
generate ""
wanted=$(judge)
case $wanted in
compile | output) ;;
*)
	echo "shrink-prog: seed $seed does not fail ($wanted)"
	exit 1
	;;
esac
"$out/bin/gen-prog" "$seed" --stats $gen_options > /dev/null 2> "$work/stats"
units=$(awk '$1 == "units" { print $2 }' "$work/stats")

# Tries to leave out each statement in turn, keeping what still fails.
skip=
id=0
while [ "$id" -lt "$units" ]; do
	if [ -z "$skip" ]; then
		candidate=$id
	else
		candidate=$skip,$id
	fi
	generate "$candidate"
	got=$(judge)
	if [ "$got" = "$wanted" ]; then
		skip=$candidate
	fi
	id=$((id + 1))
done

# Writes the reduced program and its two outputs.
generate "$skip"
judge > "$work/last"
cp "$work/prog.c" "$out/reduced.c"
echo "$skip" > "$out/skip.txt"
cp "$work/ref.out" "$out/reference.out"
if [ -f "$work/zcc.out" ]; then
	cp "$work/zcc.out" "$out/zcc.out"
fi
echo "shrink-prog: $wanted failure reduced, $units statements, skip list in $out/skip.txt, program $out/reduced.c"
exit 0
