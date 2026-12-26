#!/bin/sh
# Builds tests/shutdown-give-up-host-test.c and runs its scenarios, once with
# the test's own page write-back and once with the kernel's
# (src/kern/vm/object-sync.c).
#
#   sh tests/shutdown-give-up-host-test.sh [WORKDIR]
#
# Built with the sanitizers.  TREE (default: the top of this tree) names the
# tree the kernel sources are read from; the mutation script points it at a
# mutated copy.  Every scenario runs even after one failed, each in a process
# of its own.  The numbered scenarios run once for each number; the orders of
# random-orders lose no more healthy files, summed for each time of a
# request, than the bounds below.  ONLY, when set, names the scenarios to run
# as PROGRAM:NAME words.
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/shutdown-give-up.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

# Cuts the kernel's test of a medium out of the disk layer.
awk '
/^int$/ { held = $0; next }
held != "" && /^disk_media_status\($/ { print held; printing = 1 }
{ held = "" }
printing { print }
printing && /^}/ { exit }
' "$TREE/src/kern/block/disk.c" > "$WORK/disk-media-status.inc"

# Builds one program: build NAME [MORE COMPILER ARGUMENTS...]
build() {
	name=$1
	shift
	"$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
	    -isystem "$("$CC" -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
	    -ffunction-sections -fdata-sections -Wl,--gc-sections \
	    -Wl,--wrap=shutdown_limit_begin \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -I"$WORK" -I"$TREE/include" -I"$TREE/include/libc" -I"$TREE/src" \
	    -I"$TREE/src/kern/vm" \
	    "$TREE/src/kern/shutdown.c" "$TREE/src/kern/vfs/mount.c" \
	    "$TREE/src/kern/vfs/shutdown-limit.c" \
	    "$TREE/src/kern/block/writeback.c" "$TREE/src/kern/block/io.c" \
	    "$ROOT/tests/shutdown-give-up-host-test.c" "$@" -lpthread \
	    -o "$WORK/$name" >"$WORK/$name.build.log" 2>&1
}

# Tells whether a scenario is asked for: wanted PROGRAM NAME
wanted() {
	[ -z "${ONLY:-}" ] && return 0
	case " $ONLY " in
	*" $1:$2 "*)
		return 0
		;;
	esac
	return 1
}

# Runs a scenario once for each number, into one log: numbered PROGRAM NAME FIRST LAST
numbered() {
	program=$1
	name=$2
	number=$3
	log=$WORK/$program.$name.log
	: >"$log"
	while [ "$number" -le "$4" ]; do
		if ! ASAN_OPTIONS=detect_leaks=0 timeout 120 "$WORK/$program" "$name" "$number" >"$WORK/$program.$name.one.log" 2>&1; then
			echo "$program $name: FAIL (number $number: $(grep -m 1 -E 'FAIL|ERROR|runtime error' "$WORK/$program.$name.one.log"))"
			failed=1
			return 1
		fi
		grep -E '^(ORDER|adversary|the shutdown)' "$WORK/$program.$name.one.log" >>"$log"
		number=$((number + 1))
	done
	return 0
}

# The most healthy files random-orders may lose over its numbers, for each time of a request in ms.
ORDER_BOUNDS="6000:27 10000:22 20000:151 30000:176"

# Sums what the orders lost for each time, and holds each to its bound.
orders() {
	log=$WORK/objects.random-orders.log
	over=$(awk -v bounds="$ORDER_BOUNDS" '
		/^ORDER/ { lost[$2] += $4; good[$2] += $6 }
		END {
			count = split(bounds, list, " ")
			for (i = 1; i <= count; i++) {
				split(list[i], pair, ":")
				printf "%d ms %d/%d", pair[1], lost[pair[1]], good[pair[1]]
				if (lost[pair[1]] > pair[2])
					printf " over %d", pair[2]
				printf "; "
			}
		}' "$log")
	case $over in
	*over*)
		echo "objects random-orders: FAIL ($over)"
		failed=1
		;;
	*)
		echo "objects random-orders: PASS ($over)"
		;;
	esac
}

# Runs every scenario of one program: run NAME
run() {
	program=$1
	for name in $("$WORK/$program"); do
		wanted "$program" "$name" || continue
		if ASAN_OPTIONS=detect_leaks=0 timeout 60 "$WORK/$program" "$name" >"$WORK/$program.$name.log" 2>&1; then
			printf '%s %s\n' "$program" "$(tail -n 1 "$WORK/$program.$name.log")"
		else
			echo "$program $name: FAIL ($(grep -m 1 -E 'FAIL|ERROR|runtime error' "$WORK/$program.$name.log"))"
			failed=1
		fi
	done
}

failed=0
if build pass; then
	run pass
	if wanted pass lines-adversary && numbered pass lines-adversary 0 239; then
		echo "pass lines-adversary: PASS ($(awk '/^adversary/ { if (least == 0 || $3 < least) least = $3; if ($3 > most) most = $3 } END { printf "%d to %d tries", least, most }' "$WORK/pass.lines-adversary.log"))"
	fi
else
	echo "BUILD FAILED (see $WORK/pass.build.log)"
	failed=1
fi
if build objects -DGIVE_UP_REAL_OBJECTS "$TREE/src/kern/vm/object-sync.c"; then
	run objects
	if wanted objects one-broken-anywhere && numbered objects one-broken-anywhere 0 159; then
		echo "objects one-broken-anywhere: PASS"
	fi
	if wanted objects random-orders && numbered objects random-orders 1 200; then
		orders
	fi
else
	echo "BUILD FAILED (see $WORK/objects.build.log)"
	failed=1
fi
if [ "$failed" -ne 0 ]; then
	echo "shutdown-give-up-host-test: FAIL"
	exit 1
fi
echo "shutdown-give-up-host-test: PASS"
