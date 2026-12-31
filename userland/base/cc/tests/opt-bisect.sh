#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Finds the file, the function and the pass that make an optimized build of a
# program fail where the reference build passes.
#
# usage: sh opt-bisect.sh --compile LIST --link CMD --test CMD --out DIR
#                         [--reference FLAGS] [--suspect FLAGS] [--timeout SEC]
#
# LIST holds one compile command per line (empty lines and lines that start
# with # are skipped), each a whole cc command with -c and -o that names its
# source; the flags of the build being made are added at its end, so they
# win over the line's own -O.  CMD of --link links the objects, and CMD of
# --test judges the program: exit 0 when it is good, anything else when it
# fails (a run past SEC seconds, 60 by default, fails too).  Both run with
# sh -c in the directory of the call.  The reference flags are -O1 and the
# suspect flags -O2 by default; a pass that no level runs yet is named in the
# suspect flags with -fzcc-pass=.
#
# The search: (1) build with the reference flags, which must pass, and with
# the suspect flags, which must fail; (2) find the first file of the list
# that fails the program when the files up to it use the suspect flags; (3)
# take out short-branch, which acts on a whole file and not on one function;
# (4) find the function of that file with -fzcc-opt-range; (5) take out one
# pass at a time with -fno-zcc-pass=.
#
# DIR receives the logs and the state of the objects; nothing is removed.
# The last line of the standard output is
#
#   opt-bisect: FILE: function NAME: pass PASS
#
# or, when taking out short-branch is enough,
#
#   opt-bisect: FILE: pass short-branch
#
# (or says what could not be found).  The exit status is 0 when a pass was
# found, 1 when the failure could not be narrowed, and 2 when the call or a
# command of the build is wrong.
#

set -u
set -f

usage="usage: sh opt-bisect.sh --compile LIST --link CMD --test CMD --out DIR [--reference FLAGS] [--suspect FLAGS] [--timeout SEC]"

# The passes of the compiler, in the names cc takes.
passes="short-branch push-saves size-inline no-function-align slot-share const-arith copy-target wide-copy drop-extend place address fold-load loop-test schedule place-order test-branch rotate wide-mul compress"

list=
link=
judge=
out=
reference=-O1
suspect=-O2
limit=60

# Refuses a call without arguments with the usage line.
if [ $# -eq 0 ]; then
	echo "$usage" >&2
	exit 2
fi

# Reads the options.
while [ $# -gt 0 ]; do
	if [ $# -lt 2 ]; then
		echo "$usage" >&2
		exit 2
	fi
	case $1 in
	--compile) list=$2 ;;
	--link) link=$2 ;;
	--test) judge=$2 ;;
	--out) out=$2 ;;
	--reference) reference=$2 ;;
	--suspect) suspect=$2 ;;
	--timeout) limit=$2 ;;
	*)
		echo "$usage" >&2
		exit 2
		;;
	esac
	shift 2
done

# Requires the list, the two commands and the directory.
if [ -z "$list" ] || [ -z "$link" ] || [ -z "$judge" ] || [ -z "$out" ]; then
	echo "$usage" >&2
	exit 2
fi
if [ ! -f "$list" ]; then
	echo "opt-bisect: no compile list $list" >&2
	exit 2
fi
case $limit in
*[!0-9]* | '')
	echo "opt-bisect: bad timeout $limit" >&2
	exit 2
	;;
esac

mkdir -p "$out" || exit 2
grep -v '^[[:space:]]*#' "$list" | grep -v '^[[:space:]]*$' > "$out/list"
count=$(grep -c . "$out/list")
if [ "$count" -eq 0 ]; then
	echo "opt-bisect: the compile list is empty" >&2
	exit 2
fi

# Forgets what an earlier run built, by overwriting the state of each object.
index=1
while [ "$index" -le "$count" ]; do
	: > "$out/built.$index"
	index=$((index + 1))
done

# The line of the compile list numbered $1.
line_of() {
	sed -n "$1p" "$out/list"
}

# The source a compile line names: its last word that ends like a source.
source_of() {
	found=
	for word in $(line_of "$1"); do
		case $word in
		*.c | *.i | *.S | *.s) found=$word ;;
		esac
	done
	echo "${found:-line $1}"
}

# Compiles the file numbered $1 with the flags $2, unless its object was
# last built with them.
compile_one() {
	if [ "$(cat "$out/built.$1")" = "$2" ]; then
		return
	fi
	: > "$out/built.$1"
	if ! sh -c "$(line_of "$1") $2" > "$out/compile.log" 2>&1; then
		echo "opt-bisect: FAIL (compile of line $1 with $2, see $out/compile.log)"
		exit 2
	fi
	printf '%s\n' "$2" > "$out/built.$1"
}

# Links the objects and judges the program: 0 when it passes.
judge_program() {
	if ! sh -c "$link" > "$out/link.log" 2>&1; then
		echo "opt-bisect: FAIL (link, see $out/link.log)"
		exit 2
	fi
	timeout "$limit" sh -c "$judge" > "$out/test.log" 2>&1
}

# Builds with the suspect flags the files from 1 to $1 and, when $2 is not 0,
# the file numbered $2 with the flags $3 after the suspect ones; every other
# file with the reference flags.  Returns what the judge says.
build_and_judge() {
	number=1
	while [ "$number" -le "$count" ]; do
		flags=$reference
		if [ "$number" -le "$1" ]; then
			flags=$suspect
		fi
		if [ "$number" -eq "$2" ]; then
			flags="$suspect $3"
		fi
		compile_one "$number" "$flags"
		number=$((number + 1))
	done
	judge_program
}

# (1) The reference build passes and the suspect build fails.
echo "opt-bisect: $count files, the reference build ($reference)" >&2
if ! build_and_judge 0 0 ""; then
	echo "opt-bisect: the reference build ($reference) already fails"
	exit 1
fi
echo "opt-bisect: the suspect build ($suspect)" >&2
if build_and_judge "$count" 0 ""; then
	echo "opt-bisect: the suspect build ($suspect) passes; there is nothing to find"
	exit 1
fi

# (2) The smallest number of leading files that fails.
low=0
high=$count
while [ $((high - low)) -gt 1 ]; do
	middle=$(((low + high) / 2))
	echo "opt-bisect: files 1 to $middle" >&2
	if build_and_judge "$middle" 0 ""; then
		low=$middle
	else
		high=$middle
	fi
done
culprit=$high
file=$(source_of "$culprit")

# The files before it keep the suspect flags only when it does not fail alone.
context=0
if build_and_judge 0 "$culprit" ""; then
	context=$((culprit - 1))
	echo "opt-bisect: $file fails only with the files before it" >&2
fi

# (3) The pass that no function range confines: any function of the file
# that has it shortens the jumps of the whole file.
echo "opt-bisect: $file without short-branch" >&2
if build_and_judge "$context" "$culprit" "-fno-zcc-pass=short-branch"; then
	echo "opt-bisect: $file: pass short-branch"
	exit 0
fi

# (4) The functions of the file, numbered by the compiler.
compile_one "$culprit" "$suspect -fzcc-opt-list"
grep '^[0-9][0-9]* [^ ][^ ]*$' "$out/compile.log" > "$out/functions"
functions=$(grep -c . "$out/functions")
if [ "$functions" -eq 0 ]; then
	echo "opt-bisect: $file: no function is listed by -fzcc-opt-list"
	exit 1
fi
if ! build_and_judge "$context" "$culprit" "-fzcc-opt-range=1-0"; then
	echo "opt-bisect: $file: fails with no function given the passes"
	exit 1
fi
low=0
high=$functions
while [ $((high - low)) -gt 1 ]; do
	middle=$(((low + high) / 2))
	echo "opt-bisect: $file: functions 1 to $middle" >&2
	if build_and_judge "$context" "$culprit" "-fzcc-opt-range=1-$middle"; then
		low=$middle
	else
		high=$middle
	fi
done
name=$(sed -n "s/^$high //p" "$out/functions")

# The functions before it stay in the range only when it does not fail alone.
range=$high-$high
if build_and_judge "$context" "$culprit" "-fzcc-opt-range=$range"; then
	range=1-$high
	echo "opt-bisect: $name fails only with the functions before it" >&2
fi

# (5) The pass whose removal makes the program pass.
for pass in $passes; do
	echo "opt-bisect: $file: $name without $pass" >&2
	if build_and_judge "$context" "$culprit" "-fzcc-opt-range=$range -fno-zcc-pass=$pass"; then
		echo "opt-bisect: $file: function $name: pass $pass"
		exit 0
	fi
done

echo "opt-bisect: $file: function $name: no single pass"
exit 1
