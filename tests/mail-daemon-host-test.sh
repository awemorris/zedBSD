#!/bin/sh
# Builds Mail's resident (mailsync) for the host and runs
# tests/mail-daemon-host-test.c against it, accountd-fake and
# tests/online-fake/{server.py,graph_mail.py}, and a second server of
# tests/online-fake/gmail.py for the Google account.  One case runs the feed of
# Mail's window beside it.  The daemon's intervals are
# 120 times shorter; two further builds shorten the intervals of a round.  The
# bodies' part is built with a small cap, a short retry and its test stops.
#
#   sh tests/mail-daemon-host-test.sh OUTDIR
#
# The last line is "mail-daemon: PASS" or "mail-daemon: FAIL (number)".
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

mkdir -p "$OUT/shim/crypto" "$OUT/shim/ssl" "$OUT/shim/wayland" "$OUT/obj"
for header in crypto err x509; do
	printf '#include <openssl/%s.h>\n' "$header" > "$OUT/shim/crypto/$header.h"
done
printf '#include <openssl/ssl.h>\n' > "$OUT/shim/ssl/ssl.h"
cat > "$OUT/shim/wayland-client.h" <<'EOF2'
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
EOF2

# No compositor on the host: the system, the settings and syslog are stubs.
# syslog writes to the standard error, so that the test can read the log.
cat > "$OUT/daemon-stubs.c" <<'EOF2'
#include <keiland/keiland_settings.h>
#include <keiland/keiland_system.h>
#include <wayland-client.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>

struct kl_settings {
	int unused;
};
void openlog(const char *ident, int option, int facility) { (void)ident; (void)option; (void)facility; }
void syslog(int priority, const char *format, ...)
{
	va_list arguments;
	(void)priority;
	va_start(arguments, format);
	fputs("syslog: ", stderr);
	vfprintf(stderr, format, arguments);
	fputc('\n', stderr);
	va_end(arguments);
}
void closelog(void) {}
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
int kl_system_mail_arrived(struct kl_system *system, const struct kl_mail_arrival *arrival, uint32_t *request) { (void)system; (void)arrival; (void)request; return 0; }
int kl_system_take_notify_event(struct kl_system *system, struct kl_notify_event *event) { (void)system; (void)event; return 0; }
struct kl_settings *kl_settings_open(struct wl_display *display, const char *app) { (void)display; (void)app; return calloc(1U, sizeof(struct kl_settings)); }
void kl_settings_close(struct kl_settings *settings) { free(settings); }
int kl_settings_dispatch(struct kl_settings *settings) { (void)settings; return 0; }
int kl_settings_get_int(const struct kl_settings *settings, const char *key, int fallback) { (void)settings; (void)key; return fallback; }
EOF2

KEILAND="$ROOT/userland/desktop/libkeiland"
ONLINE="$ROOT/userland/desktop/libonline"
MAIL="$ROOT/userland/desktop/mailsync"
FLAGS="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -I$ROOT -I$ROOT/apps/keiland/include -I$OUT/shim"

# The parts all three programs share.  include/libc is searched last: only
# <sha2.h> is found there.
build_one() {
	name=$1
	source=$2
	shift 2
	# shellcheck disable=SC2086
	"$CC" $FLAGS -idirafter "$ROOT/include/libc" -DOL_DAEMON_TIME_DIV=120LL "$@" -c "$source" -o "$OUT/obj/$name.o"
}

build_one platform "$KEILAND/platform/platform-posix.c" -D_GNU_SOURCE
build_one connection "$KEILAND/online-account/connection.c" -D_GNU_SOURCE
build_one control "$ONLINE/control.c" -D_GNU_SOURCE -include "$ROOT/tests/accountd-peer-host.h"
build_one keep "$ONLINE/keep.c" -D_GNU_SOURCE
build_one daemon "$ONLINE/daemon.c"
build_one leave "$ONLINE/leave.c"
for unit in db json words stall detail sync-core sync queue queue-run tls http accounts session; do
	build_one "$unit" "$ONLINE/$unit.c"
done
build_one mjson "$ROOT/userland/desktop/mediastorage/json.c"
build_one online-account "$KEILAND/online-account/online-account.c"
build_one answer "$KEILAND/online-account/answer.c"
build_one secret "$KEILAND/online-account/secret.c"
build_one protocol "$ROOT/userland/desktop/accountd/protocol.c"
build_one sha2 "$ROOT/src/libc/openbsd-sha2.c"
for unit in mailbox waiting send stage change graph graph-read graph-fetch graph-write graph-send graph-attach graph-json \
	gmail gmail-fetch gmail-json gmail-known gmail-read gmail-send gmail-write main arrive tidy; do
	build_one "$unit" "$MAIL/$unit.c"
done
build_one services "$ROOT/tests/mail-daemon-services.c"
for unit in draft local; do
	build_one "$unit" "$MAIL/$unit.c"
done
build_one mail-keep "$MAIL/keep.c"
build_one compose "$ROOT/userland/desktop/mailer/compose.c"
build_one stubs "$OUT/daemon-stubs.c"
build_one fetch "$MAIL/fetch.c" -DMAIL_FETCH_TEST_HOOKS -DMAIL_FETCH_RETRY_MS=2000 \
	-DMAIL_FETCH_BODY_CAP=1048576ULL -DMAIL_FETCH_BODY_LOW=921600ULL

# The window's part that reads what the resident keeps, with short times.
MAILER="$ROOT/userland/desktop/mailer"
build_one feed "$MAILER/feed.c" -DML_FEED_RECHECK_MS=600 -DML_FEED_FRONT_MS=200 -DML_FEED_ABSENT_MS=800
for unit in account-read shown outbox store mime jis code parts restore; do
	build_one "$unit" "$MAILER/$unit.c"
done
# The feed frees what the writing view waits to keep; the rest of that part
# belongs to the window and is left out by the link.
build_one writing "$MAILER/writing.c" -ffunction-sections
build_one pending "$ONLINE/pending.c"
# The store writes its dates and file lines in the window's language.
build_one translate "$KEILAND/translate.c"

# The three programs differ in the intervals of a round.
build_one round "$MAIL/round.c"
build_one round-short "$MAIL/round.c" -DMAIL_ROUND_ROLES_MS=1500 -DMAIL_ROUND_TOUCHED_FOLDERS_MS=500
build_one round-cut "$MAIL/round.c" -DMAIL_ROUND_LONG_MS=200

SHARED=""
for unit in platform connection control keep daemon leave db json words stall detail sync-core sync queue queue-run \
	tls http accounts session mjson online-account answer secret protocol sha2 mailbox waiting send stage change graph graph-read \
	graph-fetch graph-write graph-send graph-attach graph-json gmail gmail-fetch gmail-json gmail-known gmail-read gmail-send gmail-write \
	mime jis code parts main arrive tidy services stubs fetch draft local mail-keep compose; do
	SHARED="$SHARED $OUT/obj/$unit.o"
done
# shellcheck disable=SC2086
"$CC" -pthread $SHARED "$OUT/obj/round.o" -o "$OUT/mailsync" -lssl -lcrypto
# shellcheck disable=SC2086
"$CC" -pthread $SHARED "$OUT/obj/round-short.o" -o "$OUT/mailsync-short" -lssl -lcrypto
# shellcheck disable=SC2086
"$CC" -pthread $SHARED "$OUT/obj/round-cut.o" -o "$OUT/mailsync-cut" -lssl -lcrypto

"$CC" $FLAGS -idirafter "$ROOT/include/libc" -pthread \
	"$ROOT/tests/mail-daemon-host-test.c" \
	"$OUT/obj/control.o" "$OUT/obj/db.o" "$OUT/obj/json.o" "$OUT/obj/words.o" "$OUT/obj/stall.o" "$OUT/obj/detail.o" \
	"$OUT/obj/sync-core.o" "$OUT/obj/queue.o" "$OUT/obj/mjson.o" "$OUT/obj/mailbox.o" "$OUT/obj/waiting.o" "$OUT/obj/sha2.o" "$OUT/obj/stage.o" \
	"$OUT/obj/pending.o" "$OUT/obj/feed.o" "$OUT/obj/account-read.o" "$OUT/obj/shown.o" "$OUT/obj/outbox.o" \
	"$OUT/obj/store.o" "$OUT/obj/mime.o" "$OUT/obj/jis.o" "$OUT/obj/code.o" "$OUT/obj/restore.o" "$OUT/obj/parts.o" \
	"$OUT/obj/writing.o" "$OUT/obj/draft.o" "$OUT/obj/local.o" "$OUT/obj/compose.o" "$OUT/obj/translate.o" \
	-Wl,--gc-sections -o "$OUT/mail-daemon-host-test" -lcrypto

RUN=$(mktemp -d "$OUT/r.XXXXXX")
mkdir -p "$RUN/certs" "$ROOT/build/tmp"
# The control socket's path has to be short.
HOMES=$(mktemp -d "$ROOT/build/tmp/m.XXX")
online_fake_certs "$RUN/certs"

printf '{"folders":[]}\n' > "$RUN/data.json"
online_fake_start_server "$ROOT" "$RUN/certs/server.pem" "$RUN/certs/server.key" \
	"$RUN/svc.port" "$RUN/svc.ctrl" "graph_mail" "$RUN/data.json" "$RUN/server.log"
SVC_PORT=$(online_fake_wait_file "$RUN/svc.port")
CTRL_PORT=$(online_fake_wait_file "$RUN/svc.ctrl")

printf '{"labels":[]}\n' > "$RUN/gmail.json"
online_fake_start_server "$ROOT" "$RUN/certs/server.pem" "$RUN/certs/server.key" \
	"$RUN/gmail.port" "$RUN/gmail.ctrl" "gmail" "$RUN/gmail.json" "$RUN/gmail.log"
GMAIL_PORT=$(online_fake_wait_file "$RUN/gmail.port")
GMAIL_CTRL=$(online_fake_wait_file "$RUN/gmail.ctrl")

failures=0
if ! timeout 600 "$OUT/mail-daemon-host-test" \
	"$OUT/mailsync" "$OUT/mailsync-short" "$OUT/mailsync-cut" "$OUT/accountd-fake" "$HOMES" \
	"$SVC_PORT" "$CTRL_PORT" "$RUN/certs/ca.pem" "$RUN/daemon.log" "$GMAIL_PORT" "$GMAIL_CTRL" > "$OUT/run.log" 2>&1; then
	failures=$((failures + 1))
fi
cat "$OUT/run.log"

# No subject, address, token or folder name may be in any log.
if grep -q -E 'SECRET_SUBJECT_91|SECRET_FOLDER_92|secret93@example\.com|MB_TOK_SECRET' \
	"$OUT/run.log" "$RUN/server.log" "$RUN/gmail.log" "$RUN/daemon.log"; then
	echo "log confidentiality check failed"
	failures=$((failures + 1))
fi

if [ "$failures" -ne 0 ]; then
	echo "mail-daemon: FAIL ($failures)"
	exit 1
fi
echo "mail-daemon: PASS"
