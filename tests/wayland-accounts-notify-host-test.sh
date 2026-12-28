#!/bin/sh
# Builds and runs the host check of the notice that an online account has to
# be signed in to again (userland/desktop/wayland/accounts.c): the lists
# given to it directly, under AddressSanitizer with
# UndefinedBehaviorSanitizer, and the zedBSD backend against the stand-in
# account daemon (tests/accountd-fake.c), under the same and under
# ThreadSanitizer.
#
#   sh tests/wayland-accounts-notify-host-test.sh OUTDIR
#
# Nothing is removed.  The last line is "accounts-notify: PASS" or
# "accounts-notify: FAIL (number)".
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
cd "$ROOT"

sh "$ROOT/tests/accountd-fake.sh" "$OUT" > "$OUT/fake-build.log"

# A socket address holds about a hundred bytes of a path.
SOCKET=$OUT/notify.sock
if [ ${#SOCKET} -gt 100 ]; then
	echo "OUTDIR is too long for a socket path: $SOCKET" >&2
	exit 2
fi

WAYLAND=userland/desktop/wayland
BACKEND=$WAYLAND/backend/zedbsd
CFLAGS="-std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fno-sanitize-recover=all -I. -I$WAYLAND -Iapps/keiland/include"
failures=0

# Runs one built test and counts a failed check or a sanitizer's report.
run() {
	name=$1
	shift
	echo "== $name"
	if ! timeout 300 env TSAN_OPTIONS=halt_on_error=0 "$@" > "$OUT/$name.log" 2>&1; then
		failures=$((failures + 1))
	fi
	cat "$OUT/$name.log"
	if grep -q -E 'WARNING: ThreadSanitizer|ERROR: AddressSanitizer|ERROR: LeakSanitizer|runtime error:' "$OUT/$name.log"; then
		echo "a sanitizer reported (see $OUT/$name.log)"
		failures=$((failures + 1))
	fi
}

$CC $CFLAGS -fsanitize=address,undefined \
	tests/wayland-accounts-notify-host-test.c userland/desktop/libkeiland/translate.c \
	-o "$OUT/lists"
run lists "$OUT/lists"

for sanitizer in address,undefined thread; do
	label=daemon-$(echo "$sanitizer" | tr ',' '-')
	$CC $CFLAGS -fsanitize=$sanitizer -pthread -DACCOUNTS_DAEMON_TEST -DACCOUNTS_SOCKET_PATH="\"$SOCKET\"" \
		tests/wayland-accounts-notify-host-test.c userland/desktop/libkeiland/translate.c \
		$BACKEND/accounts-zedbsd.c $BACKEND/daemon-link-zedbsd.c userland/desktop/accountd/protocol.c \
		-o "$OUT/$label"
	run "$label" "$OUT/$label" "$OUT/accountd-fake" "$OUT"
done

if [ "$failures" -ne 0 ]; then
	echo "accounts-notify: FAIL ($failures)"
	exit 1
fi
echo "accounts-notify: PASS"
