#!/bin/sh
# Builds tests/libc-fork-locks-io-host-test.c over the Stage-2 libc locks
# (locale-db.c, account.c, utmpx.c, syslog.c), the pthread fork hooks of
# src/libc/pthread.c, and fork() of src/libc/posix.c, and runs it over the
# host's C library under AddressSanitizer and UndefinedBehaviorSanitizer.
#
#   sh tests/libc-fork-locks-io-host-test.sh [WORKDIR]
#   CC=clang sh tests/libc-fork-locks-io-host-test.sh [WORKDIR]
#
# The last line is `libc-fork-locks-io-host-test: PASS` or `FAIL`; exits 2 if
# it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/libc-fork-locks-io.XXXXXX")}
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

# 1. locale-db.c cache lock and optional fork hooks
add "$(grep -E '^static volatile uint32_t locale_cache_lock;$' "$SRC/locale-db.c")"
add "$(extract '^cache_lock[(]void[)]$' 1 locale-db.c)"
add "$(extract '^cache_unlock[(]void[)]$' 1 locale-db.c)"
add_opt '^__locale_db_fork_lock[(]$' 1 locale-db.c
add_opt '^__locale_db_fork_unlock[(]$' 1 locale-db.c

# 2. account.c lock and optional fork hooks
add "$(grep -E '^static pthread_mutex_t account_lock =' "$SRC/account.c")"
add_opt '^__account_fork_lock[(]$' 1 account.c
add_opt '^__account_fork_unlock[(]$' 1 account.c

# 3. utmpx.c lock and optional fork hooks
add "$(grep -E '^static pthread_mutex_t utmp_lock =' "$SRC/utmpx.c")"
add_opt '^__utmpx_fork_lock[(]$' 1 utmpx.c
add_opt '^__utmpx_fork_unlock[(]$' 1 utmpx.c

# 4. syslog.c lock, dropped_messages, and optional fork hooks
add "$(grep -E '^static volatile unsigned log_lock;$' "$SRC/syslog.c")"
add "$(grep -E '^static unsigned long dropped_messages;$' "$SRC/syslog.c")"
add "$(extract '^lock_log[(]void[)]$' 1 syslog.c)"
add "$(extract '^unlock_log[(]void[)]$' 1 syslog.c)"
add_opt '^__syslog_fork_lock[(]$' 1 syslog.c
add_opt '^__syslog_fork_unlock[(]$' 1 syslog.c
add_opt '^__syslog_fork_child[(]$' 1 syslog.c

# 5. pthread fork hooks from pthread.c
add "$(extract '^__libc_threads_created[(]$' 1 pthread.c)"
add "$(extract '^__pthread_fork_prepare[(]$' 1 pthread.c)"
add "$(extract '^__pthread_fork_parent[(]$' 1 pthread.c)"
add "$(extract '^__pthread_fork_child[(]$' 1 pthread.c)"

# 6. fork() from posix.c
add "$(extract '^fork[(]$' 1 posix.c)"

"$CC" -std=gnu11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
	-fno-omit-frame-pointer -Wall -Wextra -Werror -Wno-address -Wno-unused-function -pthread -D_GNU_SOURCE \
	-DFUNCTIONS_INC="\"$WORK/functions.inc\"" \
	"$ROOT/tests/libc-fork-locks-io-host-test.c" -o "$WORK/test" || exit 2

if timeout 60 "$WORK/test"; then
	echo "libc-fork-locks-io-host-test: PASS"
	exit 0
fi
echo "libc-fork-locks-io-host-test: FAIL"
exit 1
