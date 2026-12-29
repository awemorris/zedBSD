#!/bin/sh
# Builds tests/libc-closefrom-host-test.c over closefrom() from src/libc/openbsd.c
# and spawn_close_from() / posix_spawn_file_actions_addclosefrom_np() from
# src/libc/posix.c, and checks that descriptors opened above a lowered soft
# RLIMIT_NOFILE are still closed up to the kernel limit and that the header
# constants match.
#
#   sh tests/libc-closefrom-host-test.sh [WORKDIR]
#
# The last line is `libc-closefrom-host-test: PASS` or `FAIL`; exits 2 if it
# cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libc-closefrom}
SRC=${SRC_LIBC:-$ROOT/src/libc}
mkdir -p "$WORK" || exit 2

extract() {
	awk -v pat="$2" -v prev="$3" '
		{ line[NR] = $0 }
		END {
			for (i = 1; i <= NR; i++) {
				if (line[i] ~ pat) {
					if (prev == 1) print line[i - 1]
					for (j = i; j <= NR; j++) {
						print line[j]
						if (line[j] == "}" || line[j] ~ /^\{ .*\}$/)
							break
					}
					exit
				}
			}
		}' "$1"
}

kern_open_max=$(awk '/^#define[[:space:]]+KERN_OPEN_MAX[[:space:]]+/ { print $3; exit }' "$ROOT/include/kern/filedesc.h")
if [ -z "$kern_open_max" ]; then
	echo "cannot find KERN_OPEN_MAX in include/kern/filedesc.h"
	exit 2
fi

: >"$WORK/functions.inc"
add() {
	body=$(extract "$1" "$2" "$3")
	if [ -z "$body" ]; then
		echo "cannot find $2 in $1"
		exit 2
	fi
	printf '%s\n\n' "$body" >>"$WORK/functions.inc"
}

printf '#include "%s/sysconf-internal.h"\n' "$SRC" >>"$WORK/functions.inc"
grep -E '^#define DESCRIPTOR_FALLBACK ' "$SRC/openbsd.c" >>"$WORK/functions.inc"
printf '\n' >>"$WORK/functions.inc"
add "$SRC/openbsd.c" '^descriptor_limit[(]$' 1
add "$SRC/openbsd.c" '^closefrom[(]$' 1

awk '/^enum \{/{ capture=1 } capture{ print; if ($0 ~ /^\};$/) exit }' "$SRC/posix.c" >>"$WORK/functions.inc"
printf '\n' >>"$WORK/functions.inc"
add "$SRC/posix.c" '^spawn_action_add[(]$' 1
add "$SRC/posix.c" '^posix_spawn_file_actions_init[(]$' 1
add "$SRC/posix.c" '^posix_spawn_file_actions_destroy[(]$' 1
add "$SRC/posix.c" '^posix_spawn_file_actions_addclosefrom_np[(]$' 1
add "$SRC/posix.c" '^spawn_close_from[(]$' 1

cc -std=gnu11 -O1 -g -Wall -Wextra -Werror -Wno-unused-function \
	-DKERN_OPEN_MAX_HEADER="$kern_open_max" \
	-I"$SRC" -DFUNCTIONS_INC="\"$WORK/functions.inc\"" \
	"$ROOT/tests/libc-closefrom-host-test.c" -o "$WORK/test" || exit 2

if timeout 30 "$WORK/test"; then
	echo "libc-closefrom-host-test: PASS"
	exit 0
fi
echo "libc-closefrom-host-test: FAIL"
exit 1
