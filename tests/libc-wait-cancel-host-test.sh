#!/bin/sh
# Builds tests/libc-wait-cancel-host-test.c over the real waitpid(), wait4(),
# waitid() and wait() of src/libc/posix.c, and the question they ask of
# src/libc/pthread.c, and runs it under AddressSanitizer and
# UndefinedBehaviorSanitizer.
#
#   sh tests/libc-wait-cancel-host-test.sh [WORKDIR]
#
# The functions are cut out of the source files and included with the public
# ones renamed with a zed_ prefix.  The test is built a second time without the
# thread library's function.  It also checks that no wait of the library's own
# child in posix.c and wordexp.c is left as a plain waitpid().  The last line is
# `libc-wait-cancel-host-test: PASS` or `FAIL`; exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libc-wait-cancel}
SRC=${SRC_LIBC:-$ROOT/src/libc}
CC=${CC:-cc}
mkdir -p "$WORK" || exit 2

# extract LINE-REGEX FILE: prints the line before the first match of LINE-REGEX
# (the return type) and the lines up to the closing brace in column 0.
extract() {
	awk -v pat="$1" '
		{ line[NR] = $0 }
		END {
			for (i = 1; i <= NR; i++) {
				if (line[i] ~ pat) {
					for (j = i - 1; j <= NR; j++) {
						print line[j]
						if (line[j] == "}")
							break
					}
					exit
				}
			}
		}' "$SRC/$2"
}

add() {
	if [ -z "$2" ]; then
		echo "cannot find a part of the waits in $SRC"
		exit 2
	fi
	printf '%s\n\n' "$2" >>"$1"
}

# The numbers of the calls and the flag, as the kernel's headers give them.
: >"$WORK/numbers.inc"
add "$WORK/numbers.inc" "$(awk '$1 ~ /^KERN_SYS_(waitpid|wait4|waitid)$/ && $2 == "=" { sub(/,$/, "", $3); print "#define " $1 " " $3 }' "$ROOT/include/uapi/syscall.h")"
add "$WORK/numbers.inc" "$(grep -E '^#define KERN_WAIT_CANCELABLE[[:space:]]' "$ROOT/include/uapi/thread.h")"

# wait_cancel_flag() comes first, since the waits below use it.
: >"$WORK/posix.inc"
for function in wait_cancel_flag waitpid __waitpid_nocancel wait4 wait waitid; do
	add "$WORK/posix.inc" "$(extract "^${function}[(]\$" posix.c)"
done

: >"$WORK/pthread.inc"
add "$WORK/pthread.inc" "$(extract '^__pthread_wait_cancelable[(]$' pthread.c)"
cat "$WORK/pthread.inc" "$WORK/posix.inc" >"$WORK/with-pthread.inc"

# build NAME INC [FLAG...]: builds one form of the test.
build() {
	name=$1
	inc=$2
	shift 2
	"$CC" -std=gnu11 -O1 -g -fsanitize=address,undefined \
		-fno-sanitize-recover=undefined -fno-omit-frame-pointer \
		-Wall -Wextra -Werror -D_GNU_SOURCE "$@" \
		-DNUMBERS_INC="\"$WORK/numbers.inc\"" \
		-DFUNCTIONS_INC="\"$inc\"" \
		"$ROOT/tests/libc-wait-cancel-host-test.c" -o "$WORK/$name" || exit 2
}

# The function is defined beside its weak declaration here, so the null test of
# it is always false, as the compiler may say.
build with "$WORK/with-pthread.inc" -Wno-address
build without "$WORK/posix.inc" -DWITHOUT_PTHREAD

status=0
timeout 60 "$WORK/with" || status=1
timeout 60 "$WORK/without" || status=1

# The waits for a child of the library's own are not cancellation points.
if grep -n '(void)waitpid(' "$SRC/posix.c"; then
	echo "FAIL a plain waitpid() of the library's own child is left in posix.c"
	status=1
fi
if [ "$(grep -c '(void)__waitpid_nocancel(' "$SRC/posix.c")" != 4 ]; then
	echo "FAIL posix.c does not wait for its own children in the four places"
	status=1
fi
if grep -nE '(^|[^_[:alnum:]])waitpid[(]' "$SRC/wordexp.c"; then
	echo "FAIL a plain waitpid() is left in wordexp.c"
	status=1
fi

if [ $status -eq 0 ]; then
	echo "libc-wait-cancel-host-test: PASS"
	exit 0
fi
echo "libc-wait-cancel-host-test: FAIL"
exit 1
