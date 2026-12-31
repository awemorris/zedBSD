#!/bin/bash
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Builds and runs the host tests of the ls* commands (lstable, lscpu,
# lsipc, lsblk).
#
# Usage: run-unit.sh NAME...|all
#
# A test NAME is the file tests/ls-commands/NAME-host-test.c, linked with
# the sources the table below names for it.  "all" runs every test of the
# table whose file exists and says "skip" for the others (they belong to
# phases not done yet); a NAME given by itself must exist.
#
# Every test is built with cc and clang, -std=gnu11 -D_GNU_SOURCE -Wall
# -Wextra -Werror, under AddressSanitizer and UndefinedBehaviorSanitizer,
# and run with a time limit of 60 seconds.  The test gets a fresh empty
# directory of its own as its first argument, for files it makes.
#
# Build products go under build/tmp/ls-commands-unit of the worktree (never
# removed here; Q1 cleans build/tmp).  At most 4 jobs run at once.
#
# The last line is "run-unit: PASS" or "run-unit: FAIL".

set -u

DIR=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$DIR/../.." && pwd)
WORK=$ROOT/build/tmp/ls-commands-unit
JOBS=4
LIMIT=60

# The sources each test links, as paths from the top of the tree.
sources_of() {
	case $1 in
	lstable) echo "userland/base/common/lstable.c" ;;
	lscpu) echo "userland/base/lscpu/x86-cpuid.c userland/base/lscpu/summary.c" ;;
	lsipc) echo "userland/base/lsipc/posix.c userland/base/lsipc/mqueue.c userland/base/common/lstable.c" ;;
	lsblk) echo "userland/base/lsblk/collect.c" ;;
	*) return 1 ;;
	esac
}
ALL="lstable lscpu lsipc lsblk"

if [ $# -eq 0 ]; then
	echo "usage: run-unit.sh NAME...|all" >&2
	echo "run-unit: FAIL"
	exit 1
fi

names=()
if [ "$1" = "all" ]; then
	for n in $ALL; do
		if [ -f "$DIR/$n-host-test.c" ]; then
			names+=("$n")
		else
			echo "skip: $n (tests/ls-commands/$n-host-test.c not written yet)"
		fi
	done
else
	names=("$@")
fi

mkdir -p "$WORK" || { echo "run-unit: FAIL"; exit 1; }

FLAGS="-std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -g -O1 -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all"

# Builds and runs one test with one compiler; prints one line.
build_run() {
	local name=$1 cc=$2
	local out=$WORK/$name.$cc
	local log=$out.log
	local srcs scratch
	if ! srcs=$(sources_of "$name"); then
		echo "FAIL $name ($cc): not a test of this table"
		return 1
	fi
	if [ ! -f "$DIR/$name-host-test.c" ]; then
		echo "FAIL $name ($cc): tests/ls-commands/$name-host-test.c is missing"
		return 1
	fi
	# shellcheck disable=SC2086
	if ! (cd "$ROOT" && $cc $FLAGS -I . -isystem include -I tests/ls-commands \
		"tests/ls-commands/$name-host-test.c" $srcs -o "$out") > "$log" 2>&1; then
		echo "FAIL $name ($cc): build"
		head -20 "$log"
		return 1
	fi
	scratch=$(mktemp -d "$WORK/$name.$cc.XXXXXX") || { echo "FAIL $name ($cc): scratch"; return 1; }
	if ! timeout "$LIMIT" "$out" "$scratch" >> "$log" 2>&1; then
		echo "FAIL $name ($cc): run (log $log)"
		tail -20 "$log"
		return 1
	fi
	echo "$(tail -1 "$log") ($cc)"
	return 0
}
export -f build_run sources_of
export DIR ROOT WORK LIMIT FLAGS

status=0
if [ ${#names[@]} -ne 0 ]; then
	if ! for n in "${names[@]}"; do for cc in cc clang; do echo "$n $cc"; done; done |
		xargs -P "$JOBS" -L 1 bash -c 'build_run "$0" "$1"'; then
		status=1
	fi
fi

if [ $status -ne 0 ]; then
	echo "run-unit: FAIL"
	exit 1
fi
echo "run-unit: PASS"
