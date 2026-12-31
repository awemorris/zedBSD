#!/bin/sh
# Builds and runs tests/mailer-secret-host-test.c against Mail's secret.c,
# account.c, store.c and sync.c under AddressSanitizer and
# UndefinedBehaviorSanitizer (plus ThreadSanitizer for the sync thread test),
# exercising scripted kl_secret_* fakes, wrapped read EIO injection, and an
# end-to-end run against tests/accountd-fake.c.
#
#   sh tests/mailer-secret-host-test.sh OUTDIR
#
# Nothing is removed; each run works in fresh directories under OUTDIR.  The
# last line is "mailer-secret: PASS" or "mailer-secret: FAIL (number)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
if [ $# -ne 1 ]; then
	echo "usage: $0 OUTDIR" >&2
	exit 2
fi
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$1"
OUT=$(cd "$1" && pwd -P)
CC=${CC:-cc}
export TMPDIR="$OUT"

RUN=$(mktemp -d "$OUT/r.XXXXXX")
mkdir -p "$RUN/fake" "$RUN/d" "$RUN/sync-asan" "$RUN/sync-tsan" "$RUN/main"

MAILER=$ROOT/userland/desktop/mailer
KEILAND=$ROOT/userland/desktop/libkeiland
COMMON_FLAGS="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -fno-sanitize-recover=all -I$ROOT -I$ROOT/apps/keiland/include"
ASAN_FLAGS="$COMMON_FLAGS -fsanitize=address,undefined"
TSAN_FLAGS="$COMMON_FLAGS -fsanitize=thread"

failures=0
check_sanitizer_log() {
	if grep -q -E 'WARNING: ThreadSanitizer|ERROR: AddressSanitizer|ERROR: LeakSanitizer|runtime error:' "$1"; then
		echo "sanitizer reported in $1"
		return 1
	fi
	return 0
}

# Build stand-in accountd for the end-to-end scenario.
sh "$ROOT/tests/accountd-fake.sh" "$RUN/fake-bin" > "$RUN/fake-build.log"

# 1. Scripted kl_secret_* fakes + wrapped read() for mid-read EIO.
# shellcheck disable=SC2086
"$CC" $ASAN_FLAGS -DTEST_MODE_FAKE -Wl,--wrap=read,--wrap=unlink,--wrap=fsync \
	"$ROOT/tests/mailer-secret-host-test.c" \
	"$MAILER/secret.c" "$MAILER/account.c" "$MAILER/store.c" "$MAILER/shown.c" "$MAILER/outbox.c" "$KEILAND/translate.c" "$ROOT/userland/desktop/libonline/words.c" \
	"$ROOT/userland/desktop/libonline/json.c" "$ROOT/userland/desktop/mediastorage/json.c" \
	-o "$RUN/fake/test"

for scenario in \
	migrate-1 migrate-3 migrate-save-fail enotsup no-plaintext-on-error \
	validate-loaded unread-rename-save legacy-mode0-rename-save \
	legacy-midread-eio unread-trust-pin short-circuit-16 unread-remove-one \
	forget forget-legacy-unwritable save-legacy-unwritable address-255 \
	interrupted-move retry-unwritable-legacy save-continue-on-error \
	two-windows-empty-save removal-stopped tidy; do
	scen_dir="$RUN/fake/$scenario"
	mkdir -p "$scen_dir"
	log="$scen_dir/run.log"
	if ! timeout 60 "$RUN/fake/test" "$scen_dir" "$scenario" > "$log" 2>&1; then
		cat "$log"
		echo "$scenario: failed"
		failures=$((failures + 1))
	else
		cat "$log"
		if ! check_sanitizer_log "$log"; then
			failures=$((failures + 1))
		fi
	fi
done

# 2. End-to-end with real libkeiland kl_secret_* and accountd-fake.
# pipe2, thread naming and SO_PEERCRED need _GNU_SOURCE on Linux host.
# shellcheck disable=SC2086
"$CC" $ASAN_FLAGS -D_GNU_SOURCE -c "$KEILAND/platform/platform-posix.c" -o "$RUN/d/platform-posix.o"
# shellcheck disable=SC2086
"$CC" $ASAN_FLAGS -D_GNU_SOURCE -c "$KEILAND/online-account/connection.c" -o "$RUN/d/connection.o"
# shellcheck disable=SC2086
"$CC" $ASAN_FLAGS -DTEST_MODE_DAEMON -pthread \
	"$ROOT/tests/mailer-secret-host-test.c" \
	"$MAILER/secret.c" "$MAILER/account.c" "$MAILER/store.c" "$MAILER/shown.c" "$MAILER/outbox.c" "$KEILAND/translate.c" "$ROOT/userland/desktop/libonline/words.c" \
	"$ROOT/userland/desktop/libonline/json.c" "$ROOT/userland/desktop/mediastorage/json.c" \
	"$KEILAND/online-account/secret.c" "$RUN/d/connection.o" \
	"$KEILAND/online-account/answer.c" "$KEILAND/online-account/online-account.c" \
	"$ROOT/userland/desktop/accountd/protocol.c" "$RUN/d/platform-posix.o" \
	-o "$RUN/d/test"

log="$RUN/d/run.log"
if ! timeout 60 "$RUN/d/test" "$RUN/d" "$RUN/fake-bin/accountd-fake" > "$log" 2>&1; then
	cat "$log"
	echo "daemon-e2e: failed"
	failures=$((failures + 1))
else
	cat "$log"
	if ! check_sanitizer_log "$log"; then
		failures=$((failures + 1))
	fi
fi

# 3. Sync thread guard for password_unread accounts (ASan+UBSan and TSan).
for mode in asan tsan; do
	if [ "$mode" = "asan" ]; then
		FLAGS="$ASAN_FLAGS"
		dir="$RUN/sync-asan"
	else
		FLAGS="$TSAN_FLAGS"
		dir="$RUN/sync-tsan"
	fi
	# shellcheck disable=SC2086
	"$CC" $FLAGS -D_GNU_SOURCE -c "$KEILAND/platform/thread-posix.c" -o "$dir/thread-posix.o"
	# shellcheck disable=SC2086
	"$CC" $FLAGS -D_GNU_SOURCE -c "$KEILAND/platform/socket-posix.c" -o "$dir/socket-posix.o"
	# shellcheck disable=SC2086
	"$CC" $FLAGS -DTEST_MODE_SYNC -pthread \
		"$ROOT/tests/mailer-secret-host-test.c" \
		"$MAILER/sync.c" "$dir/thread-posix.o" "$dir/socket-posix.o" \
		-o "$dir/test"
	log="$dir/run.log"
	if ! timeout 60 env TSAN_OPTIONS=halt_on_error=0:second_deadlock_stack=1 "$dir/test" > "$log" 2>&1; then
		cat "$log"
		echo "sync-$mode: failed"
		failures=$((failures + 1))
	else
		cat "$log"
		if ! check_sanitizer_log "$log"; then
			failures=$((failures + 1))
		fi
	fi
done

# 4. Direct main.c paths (status text, save failures, password retry).
MAIN_EXTRA_FLAGS=""
if "$CC" -v 2>&1 | grep -qi 'gcc version'; then
	MAIN_EXTRA_FLAGS="-Wno-format-truncation"
fi
# shellcheck disable=SC2086
"$CC" $ASAN_FLAGS $MAIN_EXTRA_FLAGS -DTEST_MODE_MAIN -I"$MAILER" \
	"$ROOT/tests/mailer-secret-host-test.c" \
	"$MAILER/secret.c" "$MAILER/account.c" "$MAILER/store.c" "$MAILER/shown.c" "$MAILER/outbox.c" "$KEILAND/translate.c" \
	"$ROOT/tests/mailer-feed-absent.c" "$ROOT/userland/desktop/libonline/words.c" \
	"$ROOT/userland/desktop/libonline/json.c" "$ROOT/userland/desktop/mediastorage/json.c" \
	-o "$RUN/main/test"

for scenario in \
	main-signed-in-save-fail main-edited-save-fail \
	main-remove-erase-fail main-missing-password-status \
	main-unread-auto-retry main-refresh-uses-job-password \
	main-retry-queue-fail main-remove-save-fail main-forget-after-save \
	main-forget-address-used main-settings-save-fail \
	main-status-selected main-status-first main-status-retry \
	main-status-words main-status-form main-status-failed \
	main-online-account; do
	scen_dir="$RUN/main/$scenario"
	mkdir -p "$scen_dir"
	log="$scen_dir/run.log"
	if ! timeout 60 "$RUN/main/test" "$scen_dir" "$scenario" > "$log" 2>&1; then
		cat "$log"
		echo "$scenario: failed"
		failures=$((failures + 1))
	else
		cat "$log"
		if ! check_sanitizer_log "$log"; then
			failures=$((failures + 1))
		fi
	fi
done

if [ "$failures" -ne 0 ]; then
	echo "mailer-secret: FAIL ($failures)"
	exit 1
fi
echo "mailer-secret: PASS"
