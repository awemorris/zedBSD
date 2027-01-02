#!/bin/sh
# Builds and runs tests/online-leave-host-test.c against normal, hold-capable,
# and crash-hooked online-sample-daemon binaries, accountd-fake, and
# tests/online-fake/{server.py,sample.py} under ASan+UBSan, checking all
# L1..L28c scenarios, 500 randomized trials, and log confidentiality.
#
#   sh tests/online-leave-host-test.sh OUTDIR
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
if [ $# -ne 1 ]; then
	echo "usage: $0 OUTDIR" >&2
	exit 2
fi

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$1"
OUT=$(cd "$1" && pwd -P)
export TMPDIR="$OUT"
CC=${CC:-cc}

. "$ROOT/tests/online-fake.sh"
trap online_fake_stop_all EXIT

sh "$ROOT/tests/accountd-fake.sh" "$OUT" > "$OUT/fake-build.log"

mkdir -p "$OUT/shim/crypto" "$OUT/shim/ssl" "$OUT/shim/wayland"
for header in crypto err x509; do
	printf '#include <openssl/%s.h>\n' "$header" > "$OUT/shim/crypto/$header.h"
done
printf '#include <openssl/ssl.h>\n' > "$OUT/shim/ssl/ssl.h"
cat > "$OUT/shim/wayland-client.h" <<'EOF'
#ifndef HOST_WAYLAND_CLIENT_H
#define HOST_WAYLAND_CLIENT_H
struct wl_display;
struct wl_display *wl_display_connect(const char *name);
void wl_display_disconnect(struct wl_display *display);
int wl_display_get_fd(struct wl_display *display);
int wl_display_flush(struct wl_display *display);
int wl_display_dispatch_pending(struct wl_display *display);
int wl_display_dispatch(struct wl_display *display);
#endif
EOF

cat > "$OUT/daemon-host-stubs.c" <<'EOF'
#include <keiland/keiland_settings.h>
#include <keiland/keiland_system.h>
#include <wayland-client.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

struct kl_settings {
	char app[64];
};
struct wl_display *wl_display_connect(const char *name) { (void)name; return NULL; }
void wl_display_disconnect(struct wl_display *display) { (void)display; }
int wl_display_get_fd(struct wl_display *display) { (void)display; return -1; }
int wl_display_flush(struct wl_display *display) { (void)display; return 0; }
int wl_display_dispatch_pending(struct wl_display *display) { (void)display; return 0; }
int wl_display_dispatch(struct wl_display *display) { (void)display; return 0; }

struct kl_system *kl_system_open(struct wl_display *display) { (void)display; return NULL; }
void kl_system_close(struct kl_system *system) { (void)system; }
int kl_system_dispatch(struct kl_system *system, unsigned *changed) { (void)system; if (changed != NULL) *changed = 0U; return 0; }
void kl_system_network_get_state(const struct kl_system *system, struct kl_network_state *state) { (void)system; memset(state, 0, sizeof(*state)); state->connected = 1U; }
void kl_system_power_get_state(const struct kl_system *system, struct kl_power_state *state) { (void)system; memset(state, 0, sizeof(*state)); state->source = KL_POWER_SOURCE_AC; state->percent = 100; }
int kl_system_notify(struct kl_system *system, const struct kl_notification *notification, uint32_t *request) { (void)system; (void)notification; (void)request; return 0; }
int kl_system_take_notify_event(struct kl_system *system, struct kl_notify_event *event) { (void)system; (void)event; return 0; }

struct kl_settings *kl_settings_open(struct wl_display *display, const char *app)
{
	struct kl_settings *s;
	(void)display;
	s = calloc(1U, sizeof(*s));
	if (s != NULL && app != NULL)
		snprintf(s->app, sizeof(s->app), "%s", app);
	return s;
}
void kl_settings_close(struct kl_settings *settings) { free(settings); }
int kl_settings_dispatch(struct kl_settings *settings) { (void)settings; return 0; }
int kl_settings_get_int(const struct kl_settings *settings, const char *key, int fallback)
{
	(void)settings; (void)key; return fallback;
}
EOF

cat > "$OUT/crash-hooks.c" <<'EOF'
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <limits.h>

static int check_tag_file(const char *fname, const char *prefix, const char *tag)
{
	const char *home;
	char path[PATH_MAX];
	char buf[256];
	FILE *f;
	size_t plen;

	home = getenv("HOME");
	if (home == NULL || home[0] != '/')
		return 0;
	snprintf(path, sizeof(path), "%s/%s", home, fname);
	f = fopen(path, "r");
	if (f == NULL)
		return 0;
	if (fgets(buf, sizeof(buf), f) == NULL) {
		fclose(f);
		return 0;
	}
	fclose(f);
	buf[strcspn(buf, "\r\n")] = '\0';
	plen = strlen(prefix);
	if (strncmp(buf, prefix, plen) == 0 && strcmp(buf + plen, tag) == 0)
		return 1;
	return 0;
}

int ol_keep_test_fail_hook(const char *point)
{
	return check_tag_file("fail-tag", "keep:", point);
}

void ol_leave_test_stop_hook(const char *tag)
{
	if (check_tag_file("crash-tag", "leave:", tag) != 0)
		_exit(99);
}
EOF

# Intercept keep finish_rename for L3 crash testing when crash-tag == keep:finish_rename.
cat > "$OUT/crash-hooks-keep.c" <<'EOF'
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <limits.h>

static int check_tag_file(const char *fname, const char *prefix, const char *tag)
{
	const char *home;
	char path[PATH_MAX];
	char buf[256];
	FILE *f;
	size_t plen;

	home = getenv("HOME");
	if (home == NULL || home[0] != '/')
		return 0;
	snprintf(path, sizeof(path), "%s/%s", home, fname);
	f = fopen(path, "r");
	if (f == NULL)
		return 0;
	if (fgets(buf, sizeof(buf), f) == NULL) {
		fclose(f);
		return 0;
	}
	fclose(f);
	buf[strcspn(buf, "\r\n")] = '\0';
	plen = strlen(prefix);
	if (strncmp(buf, prefix, plen) == 0 && strcmp(buf + plen, tag) == 0)
		return 1;
	return 0;
}

int ol_keep_test_fail_hook(const char *point)
{
	if (check_tag_file("crash-tag", "keep:", point) != 0)
		_exit(99);
	return check_tag_file("fail-tag", "keep:", point);
}

void ol_leave_test_stop_hook(const char *tag)
{
	if (check_tag_file("crash-tag", "leave:", tag) != 0)
		_exit(99);
}
EOF

RUN=$(mktemp -d "$OUT/r.XXXXXX")
mkdir -p "$ROOT/build/tmp"
# The control socket's path must fit a socket's name however long the tree's
# is, so the test runs beside the homes and names them through the current
# directory.
cd "$ROOT/build/tmp"
HOMES=/proc/self/cwd/$(mktemp -d l.XXX)
mkdir -p "$RUN/certs"
online_fake_certs "$RUN/certs"

cat > "$RUN/data.json" <<'EOF'
{"items":[]}
EOF

touch "$RUN/server-main.log"
online_fake_start_server "$ROOT" "$RUN/certs/server.pem" "$RUN/certs/server.key" \
	"$RUN/main.port" "$RUN/main.ctrl" "sample" "$RUN/data.json" "$RUN/server-main.log"
MAIN_PORT=$(online_fake_wait_file "$RUN/main.port")
MAIN_CTRL=$(online_fake_wait_file "$RUN/main.ctrl")

KEILAND="$ROOT/userland/desktop/libkeiland"
ONLINE="$ROOT/userland/desktop/libonline"
CFLAGS="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -fno-sanitize-recover=all -fsanitize=address,undefined -I$ROOT -I$ROOT/apps/keiland/include -I$OUT/shim"

"$CC" $CFLAGS -D_GNU_SOURCE -c "$KEILAND/platform/platform-posix.c" -o "$OUT/platform-posix.o"
"$CC" $CFLAGS -D_GNU_SOURCE -c "$KEILAND/online-account/connection.c" -o "$OUT/connection.o"
"$CC" $CFLAGS -D_GNU_SOURCE -include "$ROOT/tests/accountd-peer-host.h" -c "$ONLINE/control.c" -o "$OUT/control.o"
"$CC" $CFLAGS -D_GNU_SOURCE -c "$ONLINE/keep.c" -o "$OUT/keep.o"
"$CC" $CFLAGS -D_GNU_SOURCE -DOL_KEEP_TEST_HOOKS -c "$ONLINE/keep.c" -o "$OUT/keep-hook.o"

COMMON_DAEMON_SRCS="
	$ONLINE/daemon.c
	$OUT/control.o
	$ONLINE/db.c $ONLINE/json.c $ONLINE/words.c $ONLINE/stall.c $ONLINE/detail.c
	$ONLINE/sync-core.c $ONLINE/sync.c $ONLINE/queue.c $ONLINE/queue-run.c
	$ONLINE/tls.c $ONLINE/http.c $ONLINE/accounts.c $ONLINE/session.c
	$ROOT/userland/desktop/mediastorage/json.c
	$KEILAND/online-account/online-account.c $OUT/connection.o
	$KEILAND/online-account/answer.c $KEILAND/online-account/secret.c
	$ROOT/userland/desktop/accountd/protocol.c $OUT/platform-posix.o
"

"$CC" $CFLAGS -pthread \
	-DOL_DAEMON_TIME_DIV=120LL \
	-DSAMPLE_DEFAULT_PORT="${MAIN_PORT}U" \
	-DSAMPLE_CA_FILE="\"$RUN/certs/ca.pem\"" \
	"$ROOT/tests/online-sample-daemon.c" \
	"$OUT/daemon-host-stubs.c" \
	"$ONLINE/leave.c" "$OUT/keep.o" \
	$COMMON_DAEMON_SRCS \
	-o "$OUT/online-sample-daemon" -lssl -lcrypto

"$CC" $CFLAGS -pthread \
	-DOL_DAEMON_TIME_DIV=120LL \
	-DSAMPLE_ENABLE_HOLD=1 \
	-DSAMPLE_DEFAULT_PORT="${MAIN_PORT}U" \
	-DSAMPLE_CA_FILE="\"$RUN/certs/ca.pem\"" \
	"$ROOT/tests/online-sample-daemon.c" \
	"$OUT/daemon-host-stubs.c" \
	"$ONLINE/leave.c" "$OUT/keep.o" \
	$COMMON_DAEMON_SRCS \
	-o "$OUT/online-sample-daemon-hold" -lssl -lcrypto

"$CC" $CFLAGS -pthread \
	-DOL_DAEMON_TIME_DIV=120LL \
	-DOL_LEAVE_TEST_HOOKS \
	-DSAMPLE_DEFAULT_PORT="${MAIN_PORT}U" \
	-DSAMPLE_CA_FILE="\"$RUN/certs/ca.pem\"" \
	"$ROOT/tests/online-sample-daemon.c" \
	"$OUT/daemon-host-stubs.c" \
	"$OUT/crash-hooks-keep.c" \
	"$ONLINE/leave.c" "$OUT/keep-hook.o" \
	$COMMON_DAEMON_SRCS \
	-o "$OUT/online-sample-daemon-crash" -lssl -lcrypto

"$CC" $CFLAGS -pthread \
	"$ROOT/tests/online-leave-host-test.c" \
	"$OUT/control.o" "$OUT/keep.o" "$ONLINE/leave.c" \
	"$ONLINE/db.c" "$ONLINE/json.c" "$ONLINE/words.c" "$ONLINE/stall.c" "$ONLINE/detail.c" \
	"$ONLINE/sync-core.c" "$ONLINE/queue.c" \
	"$ROOT/userland/desktop/mediastorage/json.c" \
	-o "$OUT/online-leave-host-test"

failures=0
if ! timeout 240 "$OUT/online-leave-host-test" \
	"$OUT/online-sample-daemon" \
	"$OUT/online-sample-daemon-hold" \
	"$OUT/online-sample-daemon-crash" \
	"$OUT/accountd-fake" \
	"$HOMES" \
	"$MAIN_PORT" "$MAIN_CTRL" > "$OUT/run.log" 2>&1; then
	failures=$((failures + 1))
fi
cat "$OUT/run.log"

if grep -q -E 'WARNING: ThreadSanitizer|ERROR: AddressSanitizer|ERROR: LeakSanitizer|runtime error:' "$OUT/run.log"; then
	echo "sanitizer report detected (see $OUT/run.log)"
	failures=$((failures + 1))
fi

if grep -q -E 'TOK_SECRET_1|TOK_SECRET_2|alice@example\.com|TOK_STAY_1234567890123456789012' "$OUT/run.log" "$RUN"/server-*.log; then
	echo "log confidentiality check failed"
	failures=$((failures + 1))
fi

if [ "$failures" -ne 0 ]; then
	echo "online-leave: FAIL ($failures)"
	exit 1
fi
echo "online-leave: PASS"
