#!/bin/sh
# Builds libkeiland's account client (online-account/*.c with the daemon's
# protocol module) with tests/accountd-client-host-test.c and the stand-in
# daemon tests/accountd-fake.c, and runs the test twice: under
# AddressSanitizer with UndefinedBehaviorSanitizer, and under
# ThreadSanitizer.
#
#   sh tests/accountd-client-host-test.sh OUTDIR
#
# Nothing is removed.  The last line is "accountd-client: PASS" or
# "accountd-client: FAIL (number)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
if [ $# -ne 1 ]; then
	echo "usage: $0 OUTDIR" >&2
	exit 2
fi
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=$1
CC=${CC:-cc}
mkdir -p "$OUT"
OUT=$(cd "$OUT" && pwd)
export TMPDIR="$OUT"

sh "$ROOT/tests/accountd-fake.sh" "$OUT" > "$OUT/fake-build.log"

KEILAND=$ROOT/userland/desktop/libkeiland
CFLAGS="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -fno-sanitize-recover=all -I$ROOT -I$ROOT/apps/keiland/include"
failures=0

for sanitizer in address,undefined thread; do
	name=$(echo "$sanitizer" | tr ',' '-')
	directory=$OUT/$name
	mkdir -p "$directory"
	# pipe2, thread names and SO_PEERCRED are GNU's on the host.
	$CC $CFLAGS -D_GNU_SOURCE -fsanitize=$sanitizer -c "$KEILAND/platform/platform-posix.c" -o "$directory/platform-posix.o"
	$CC $CFLAGS -D_GNU_SOURCE -fsanitize=$sanitizer -c "$KEILAND/online-account/connection.c" -o "$directory/connection.o"
	$CC $CFLAGS -fsanitize=$sanitizer -pthread \
		"$ROOT/tests/accountd-client-host-test.c" \
		"$KEILAND/online-account/online-account.c" "$directory/connection.o" \
		"$KEILAND/online-account/answer.c" "$KEILAND/online-account/secret.c" \
		"$ROOT/userland/desktop/accountd/protocol.c" "$directory/platform-posix.o" \
		-o "$directory/test"
	echo "== $sanitizer"
	if ! timeout 600 env TSAN_OPTIONS=halt_on_error=0:second_deadlock_stack=1 "$directory/test" "$OUT/accountd-fake" "$directory" > "$directory/run.log" 2>&1; then
		failures=$((failures + 1))
	fi
	cat "$directory/run.log"
	# A sanitizer's report fails the run even when the checks passed.
	if grep -q -E 'WARNING: ThreadSanitizer|ERROR: AddressSanitizer|ERROR: LeakSanitizer|runtime error:' "$directory/run.log"; then
		echo "a sanitizer reported (see $directory/run.log)"
		failures=$((failures + 1))
	fi
done

if [ "$failures" -ne 0 ]; then
	echo "accountd-client: FAIL ($failures)"
	exit 1
fi
echo "accountd-client: PASS"
