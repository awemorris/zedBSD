#!/bin/bash
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Builds and runs the host tests of the ACE audio driver.
#
# Usage: run-unit.sh NAME...|all
#
# A test NAME is the file unit/NAME.c.  An optional unit/NAME.link lists the
# driver sources (names relative to src/drivers/audio/ace, one per line, or
# "all" for every .c) to link with it.  A line "!NAME" takes a driver source
# out of the list wherever it was added, and a line "@NAME" adds a source of
# the tests (a name relative to this directory).  The shared test tools (fake
# kernel, register and bus models, framework fake) are always linked.
#
# Every test is built with cc and clang, with -std=gnu89 -pedantic -Wall
# -Wextra -Werror, under AddressSanitizer with UndefinedBehaviorSanitizer; a
# test whose name starts with "t-conc" is built again under ThreadSanitizer
# (which cannot be combined with AddressSanitizer).  The kernel headers are
# the real ones (-isystem include), except kern/thread.h, whose host shadow
# is in fake/.  The last line is "run-unit: PASS" or "run-unit: FAIL".
#
# Build products go under build/tmp/ws443-unit of the worktree.  At most 4
# jobs run at once.
#
# Environment: ZEDBSD_DIRECT_PYTHON and PATH are not used here.

set -u

DIR=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$DIR/../.." && pwd)
WORK=$ROOT/build/tmp/ws443-unit
JOBS=4
LIMIT=300

TOOLS="fake-kern.c regmodel.c sdwmodel.c acpimodel.c ampmodel.c fake-audio.c fake-pci.c fake-dma.c"

if [ $# -eq 0 ]; then
	echo "usage: run-unit.sh NAME...|all" >&2
	echo "run-unit: FAIL"
	exit 1
fi

names=()
if [ "$1" = "all" ]; then
	for f in "$DIR"/unit/*.c; do
		[ -e "$f" ] || continue
		names+=("$(basename "$f" .c)")
	done
else
	names=("$@")
fi

mkdir -p "$WORK" || { echo "run-unit: FAIL"; exit 1; }
rm_work() { :; }

CFLAGS_COMMON="-std=gnu89 -pedantic -Wall -Wextra -Werror -Wno-long-long -g -O1 -fno-omit-frame-pointer -pthread"
INCLUDES="-I $DIR -I $DIR/fake -isystem $ROOT/include -I $ROOT/src/drivers/audio/ace"

# build_run NAME CC SANITIZER
build_run() {
	local name=$1 cc=$2 san=$3
	local out=$WORK/$name.$cc.$san
	local log=$out.log
	local sources=() link=() removed=() extra=() kept=() skip r f
	local flags="$CFLAGS_COMMON"
	case $san in
	asan) flags="$flags -fsanitize=address,undefined -fno-sanitize-recover=undefined" ;;
	tsan) flags="$flags -fsanitize=thread" ;;
	esac
	if [ ! -f "$DIR/unit/$name.c" ]; then
		echo "no such test: $name" > "$log"
		return 1
	fi
	for t in $TOOLS; do sources+=("$DIR/$t"); done
	sources+=("$DIR/unit/$name.c")
	if [ -f "$DIR/unit/$name.link" ]; then
		while read -r line; do
			[ -z "$line" ] && continue
			case $line in
			"all")
				for f in "$ROOT"/src/drivers/audio/ace/*.c; do sources+=("$f"); done
				;;
			"!"*)
				removed+=("$ROOT/src/drivers/audio/ace/${line#!}")
				;;
			"@"*)
				extra+=("$DIR/${line#@}")
				;;
			*)
				sources+=("$ROOT/src/drivers/audio/ace/$line")
				;;
			esac
		done < "$DIR/unit/$name.link"
		for f in "${sources[@]}"; do
			skip=0
			for r in "${removed[@]}"; do
				[ "$f" = "$r" ] && skip=1
			done
			[ $skip -eq 0 ] && kept+=("$f")
		done
		sources=("${kept[@]}" "${extra[@]}")
	fi
	{
		echo "== $cc $san $name"
		"$cc" $flags $INCLUDES "${sources[@]}" -o "$out" || return 1
		(cd "$WORK" && timeout $LIMIT "$out") || return 1
	} > "$log" 2>&1
	return $?
}

run_one() {
	local name=$1 cc=$2 san=$3
	if build_run "$name" "$cc" "$san"; then
		echo "ok    $name $cc $san"
	else
		echo "FAIL  $name $cc $san"
		sed 's/^/    /' "$WORK/$name.$cc.$san.log" | tail -30
		return 1
	fi
}

jobs_list=()
for name in "${names[@]}"; do
	for cc in cc clang; do
		jobs_list+=("$name $cc asan")
	done
	case $name in
	t-conc*) jobs_list+=("$name cc tsan" "$name clang tsan") ;;
	esac
done

failed=0
running=0
pids=()
for job in "${jobs_list[@]}"; do
	set -- $job
	run_one "$1" "$2" "$3" &
	pids+=($!)
	running=$((running + 1))
	if [ $running -ge $JOBS ]; then
		wait -n || failed=1
		running=$((running - 1))
	fi
done
while [ $running -gt 0 ]; do
	wait -n || failed=1
	running=$((running - 1))
done

if [ $failed -ne 0 ]; then
	echo "run-unit: FAIL"
	exit 1
fi
echo "run-unit: PASS"
