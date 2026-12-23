#!/bin/sh
# Builds tests/libc-system-host-test.c over the real system() of
# src/libc/stdlib-extra.c, and the fork hooks of src/libc/pthread.c, and
# runs them over the host's C library under
# AddressSanitizer and UndefinedBehaviorSanitizer.
#
#   CC=gcc sh tests/libc-system-host-test.sh [WORKDIR]
#
# system(), its static functions and its file variables, and the hooks fork()
# runs with the variables they use, are cut out of the source files and
# included with system named zed_system.  The last line is
# `libc-system-host-test: PASS` or `FAIL`; exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libc-system}
SRC=${SRC_LIBC:-$ROOT/src/libc}
CC=${CC:-cc}
mkdir -p "$WORK" || exit 2

# extract LINE-REGEX BEFORE [FILE]: prints BEFORE lines and the lines from the
# first match of LINE-REGEX up to the closing brace in column 0.
extract() {
	awk -v pat="$1" -v before="$2" '
		{ line[NR] = $0 }
		END {
			for (i = 1; i <= NR; i++) {
				if (line[i] ~ pat) {
					for (j = i - before; j <= NR; j++) {
						print line[j]
						if (line[j] == "}" || line[j] == "};")
							break
					}
					exit
				}
			}
		}' "$SRC/${3:-stdlib-extra.c}"
}

: >"$WORK/functions.inc"
add() {
	if [ -z "$1" ]; then
		echo "cannot find a part of system() or of the fork hooks in $SRC"
		exit 2
	fi
	printf '%s\n\n' "$1" >>"$WORK/functions.inc"
}
add "$(extract '^struct system_call_state [{]$' 0)"
add "$(grep -E '^(static|extern) .*system_(lock|unlock|running|interrupt|quit|fork_child)[)]?([(]void[)])?;$' "$SRC/stdlib-extra.c")"
add "$(grep -E '^static void system_[a-z_]+[(].*[)];$' "$SRC/stdlib-extra.c")"
add "$(extract '^system[(]$' 1)"
add "$(extract '^system_signals_enter[(]$' 1)"
add "$(extract '^system_signals_leave[(]$' 1)"
add "$(extract '^system_cancelled[(]$' 1)"
add "$(extract '^system_fork_child[(]$' 1)"
add "$(extract '^system_restore_ignored[(]$' 1)"
add "$(grep -E '^(static volatile uint32_t |void [(][*]__libc_)system_[a-z_]+([)][(]void[)])?;$' "$SRC/pthread.c")"
add "$(extract '^__libc_system_lock[(]$' 1 pthread.c)"
add "$(extract '^__libc_system_unlock[(]$' 1 pthread.c)"
add "$(extract '^__pthread_fork_prepare[(]$' 1 pthread.c)"
add "$(extract '^__pthread_fork_parent[(]$' 1 pthread.c)"
add "$(extract '^__pthread_fork_child[(]$' 1 pthread.c)"

"$CC" -std=gnu11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
	-fno-omit-frame-pointer -Wall -Wextra -Werror -pthread -D_GNU_SOURCE \
	-DFUNCTIONS_INC="\"$WORK/functions.inc\"" \
	"$ROOT/tests/libc-system-host-test.c" -o "$WORK/test" || exit 2

# Some commands signal their whole process group; the test gives each case a
# group of its own, and the time limit ends a case that never returns.
if timeout 120 "$WORK/test"; then
	echo "libc-system-host-test: PASS"
	exit 0
fi
echo "libc-system-host-test: FAIL"
exit 1
