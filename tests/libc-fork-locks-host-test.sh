#!/bin/sh
# Builds tests/libc-fork-locks-host-test.c over the Stage-1 leaf libc locks
# (timezone in posix.c, random.c, random48.c, locale.c, resolver.c) and fork()
# of src/libc/posix.c, and runs it over the host's C library under
# AddressSanitizer and UndefinedBehaviorSanitizer.
#
#   CC=clang sh tests/libc-fork-locks-host-test.sh [WORKDIR]
#
# The last line is `libc-fork-locks-host-test: PASS` or `FAIL`; exits 2 if it
# cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/libc-fork-locks.XXXXXX")}
SRC=${SRC_LIBC:-$ROOT/src/libc}
CC=${CC:-cc}
mkdir -p "$WORK" || exit 2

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
		}' "$SRC/$3"
}

: >"$WORK/functions.inc"
add() {
	if [ -z "$1" ]; then
		echo "cannot find a required function or variable in $SRC"
		exit 2
	fi
	printf '%s\n\n' "$1" >>"$WORK/functions.inc"
}

add_opt() {
	body=$(extract "$1" "$2" "$3")
	if [ -n "$body" ]; then
		printf '%s\n\n' "$body" >>"$WORK/functions.inc"
	fi
}

# 1. timezone_lock + acquire/release from posix.c
add "$(grep -E '^static volatile uint32_t timezone_lock;$' "$SRC/posix.c")"
add "$(extract '^timezone_acquire[(]$' 1 posix.c)"
add "$(extract '^timezone_release[(]$' 1 posix.c)"

# 2. random.c state, lock, random/srandom, and optional fork hooks
add "$(awk '/^enum \{ TYPE_0 = 0/,/^type_for_size[(]/ { if ($0 ~ /^static int$/ || $0 ~ /^type_for_size/) exit; print }' "$SRC/random.c")"
add_opt '^__random_fork_lock[(]$' 1 random.c
add_opt '^__random_fork_unlock[(]$' 1 random.c

# 3. random48.c state, lock, lrand48/srand48, and optional fork hooks
add "$(awk '/^#define MASK48/,/^unsigned short \*$/ { if ($0 ~ /^unsigned short \*$/) exit; print }' "$SRC/random48.c")"
add_opt '^__random48_fork_lock[(]$' 1 random48.c
add_opt '^__random48_fork_unlock[(]$' 1 random48.c

# 4. locale.c lock, textdomain state/function, and optional fork hooks
add "$(grep -E '^static volatile uint32_t locale_lock_word;$' "$SRC/locale.c")"
add "$(extract '^locale_lock[(]void[)]$' 1 locale.c)"
add "$(extract '^locale_unlock[(]void[)]$' 1 locale.c)"
add "$(extract '^textdomain[(]const char [*]domainname[)]$' 1 locale.c)"
add_opt '^__locale_fork_lock[(]$' 1 locale.c
add_opt '^__locale_fork_unlock[(]$' 1 locale.c

# 5. resolver.c counter lock, query_id, and optional fork hooks
add "$(grep -E '^static pthread_mutex_t resolver_counter_lock =' "$SRC/resolver.c")"
add "$(grep -E '^static uint32_t resolver_counter;$' "$SRC/resolver.c")"
reseed_var=$(grep -E '^static volatile uint32_t resolver_fork_reseed;$' "$SRC/resolver.c")
if [ -n "$reseed_var" ]; then
	printf '%s\n\n' "$reseed_var" >>"$WORK/functions.inc"
fi
add "$(extract '^query_id[(]$' 1 resolver.c)"
add_opt '^__resolver_fork_lock[(]$' 1 resolver.c
add_opt '^__resolver_fork_unlock[(]$' 1 resolver.c
add_opt '^__resolver_fork_child[(]$' 1 resolver.c

# 6. fork() from posix.c
add "$(extract '^fork[(]$' 1 posix.c)"

"$CC" -std=gnu11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
	-fno-omit-frame-pointer -Wall -Wextra -Werror -Wno-address -Wno-unused-function -pthread -D_GNU_SOURCE \
	-DFUNCTIONS_INC="\"$WORK/functions.inc\"" \
	"$ROOT/tests/libc-fork-locks-host-test.c" -o "$WORK/test" || exit 2

if timeout 60 "$WORK/test"; then
	echo "libc-fork-locks-host-test: PASS"
	exit 0
fi
echo "libc-fork-locks-host-test: FAIL"
exit 1
