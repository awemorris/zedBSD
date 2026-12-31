#!/bin/sh
# Builds tests/libc-stdlib-fork-host-test.c over the exit-handler and fallback
# random functions of src/libc/stdlib-extra.c and fork() of src/libc/posix.c,
# and runs it over the host's C library under AddressSanitizer and
# UndefinedBehaviorSanitizer.
#
#   CC=clang sh tests/libc-stdlib-fork-host-test.sh [WORKDIR]
#
# The last line is `libc-stdlib-fork-host-test: PASS` or `FAIL`; exits 2 if it
# cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/libc-stdlib-fork.XXXXXX")}
SRC=${SRC_LIBC:-$ROOT/src/libc}
CC=${CC:-cc}
mkdir -p "$WORK" || exit 2

# extract LINE-REGEX BEFORE FILE: prints BEFORE lines and the lines from the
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
		}' "$SRC/$3"
}

: >"$WORK/functions.inc"
add() {
	if [ -z "$1" ]; then
		echo "cannot find a required function or type in $SRC"
		exit 2
	fi
	printf '%s\n\n' "$1" >>"$WORK/functions.inc"
}

add "$(grep -E '^#define EXIT_HANDLER_FIRST_BLOCK ' "$SRC/stdlib-extra.c")"
add "$(extract '^struct exit_handler [{]$' 0 stdlib-extra.c)"
add "$(extract '^struct exit_handler_list [{]$' 0 stdlib-extra.c)"
add "$(grep -E '^static struct exit_handler (exit|quick)_handler_block' "$SRC/stdlib-extra.c")"
add "$(extract '^static struct exit_handler_list exit_handlers =' 0 stdlib-extra.c)"
add "$(extract '^static struct exit_handler_list quick_handlers =' 0 stdlib-extra.c)"
add "$(grep -E '^static volatile uint32_t handler_lock;$' "$SRC/stdlib-extra.c")"
add "$(grep -E '^static .*exit_handler_[a-z_]+[(].*[)];$' "$SRC/stdlib-extra.c")"
add "$(awk '/^static void lock_handlers[(]void[)]$/,/^static void unlock_handlers[(]void[)]$/ { print } /^[{] __atomic_store_n\(&handler_lock/ { print }' "$SRC/stdlib-extra.c")"
add "$(grep -E '^static volatile uintptr_t exit_owner;$' "$SRC/stdlib-extra.c")"
add "$(extract '^atexit[(]$' 1 stdlib-extra.c)"
add "$(extract '^__cxa_atexit[(]$' 1 stdlib-extra.c)"
add "$(extract '^__cxa_finalize[(]$' 1 stdlib-extra.c)"
add "$(extract '^at_quick_exit[(]$' 1 stdlib-extra.c)"
add "$(extract '^__libc_run_exit_handlers[(]$' 1 stdlib-extra.c)"
add "$(extract '^__libc_run_quick_exit_handlers[(]$' 1 stdlib-extra.c)"
add "$(extract '^exit_handler_owner[(]$' 1 stdlib-extra.c)"
add "$(extract '^exit_handler_add[(]$' 1 stdlib-extra.c)"
add "$(extract '^exit_handler_take[(]$' 1 stdlib-extra.c)"
add "$(extract '^exit_handler_run[(]$' 1 stdlib-extra.c)"

# Fallback random state and functions from stdlib-extra.c.
add "$(awk '/^static uint32_t random_state_words\[16\];$/,/^void srandomdev[(]void[)]/ { if ($0 ~ /^void srandomdev/) exit; print }' "$SRC/stdlib-extra.c")"

# Optional fork-held state and fork hooks in stdlib-extra.c.
held_var=$(grep -E '^static unsigned stdlib_fork_held;$' "$SRC/stdlib-extra.c")
if [ -n "$held_var" ]; then
	printf '%s\n\n' "$held_var" >>"$WORK/functions.inc"
fi
for hook in __stdlib_fork_prepare __stdlib_fork_parent __stdlib_fork_child; do
	body=$(extract "^${hook}[(]$" 1 stdlib-extra.c)
	if [ -n "$body" ]; then
		printf '%s\n\n' "$body" >>"$WORK/functions.inc"
	fi
done

# fork() from posix.c, which calls the libc fork hooks.
add "$(extract '^fork[(]$' 1 posix.c)"

"$CC" -std=gnu11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
	-fno-omit-frame-pointer -Wall -Wextra -Werror -Wno-address -pthread -D_GNU_SOURCE \
	-DFUNCTIONS_INC="\"$WORK/functions.inc\"" \
	"$ROOT/tests/libc-stdlib-fork-host-test.c" -o "$WORK/test" || exit 2

if timeout 60 "$WORK/test"; then
	echo "libc-stdlib-fork-host-test: PASS"
	exit 0
fi
echo "libc-stdlib-fork-host-test: FAIL"
exit 1
