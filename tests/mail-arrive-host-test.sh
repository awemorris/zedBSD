#!/bin/sh
# Builds Mail's resident (mailsync) for the host and runs
# tests/mail-arrive-host-test.c against it, accountd-fake and
# tests/online-fake/{server.py,graph_mail.py}: what the resident tells the
# compositor of new mail, of a sign-in code and of mail it could not send.
# The compositor's part is a stub that writes one line for each notification
# and each arrival into a file.  The daemon's intervals are 120 times shorter.
#
#   sh tests/mail-arrive-host-test.sh OUTDIR
#
# The last line is "mail-arrive: PASS" or "mail-arrive: FAIL (number)".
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

# No compositor on the host.  A stand-in one answers: what the resident tells
# it goes to the file MAIL_TEST_NOTES names, and a press of a notification
# comes when the file MAIL_TEST_PRESS names is there.  The power is a battery,
# so that no body is read ahead.
cat > "$OUT/arrive-stubs.c" <<'EOF2'
#include <keiland/keiland_settings.h>
#include <keiland/keiland_system.h>
#include <wayland-client.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

struct kl_settings {
	int unused;
};
static int stub_token;
static int stub_pressed;

void mail_send_test_stop(const char *tag);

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
struct wl_display *wl_display_connect(const char *name) { (void)name; return (struct wl_display *)&stub_token; }
void wl_display_disconnect(struct wl_display *display) { (void)display; }
int wl_display_get_fd(struct wl_display *display) { (void)display; return -1; }
int wl_display_flush(struct wl_display *display) { (void)display; return 0; }
int wl_display_dispatch_pending(struct wl_display *display) { (void)display; return 0; }
int wl_display_dispatch(struct wl_display *display) { (void)display; return 0; }
struct kl_system *kl_system_open(struct wl_display *display) { (void)display; return (struct kl_system *)&stub_token; }
void kl_system_close(struct kl_system *system) { (void)system; }
int kl_system_dispatch(struct kl_system *system, unsigned *changed)
{
	const char *press;

	(void)system;
	if (changed != NULL)
		*changed = 0U;
	press = getenv("MAIL_TEST_PRESS");
	if (press != NULL && changed != NULL && unlink(press) == 0) {
		stub_pressed = 1;
		*changed = KL_SYSTEM_CHANGED_NOTIFY;
	}
	return 0;
}
void kl_system_network_get_state(const struct kl_system *system, struct kl_network_state *state) { (void)system; memset(state, 0, sizeof(*state)); state->connected = 1U; }
void kl_system_power_get_state(const struct kl_system *system, struct kl_power_state *state) { (void)system; memset(state, 0, sizeof(*state)); state->source = KL_POWER_SOURCE_BATTERY; state->percent = 100; }

/* Appends one line of words parted by tabs. */
static void stub_note(const char *kind, const char *one, const char *two, const char *three, const char *four)
{
	const char *path;
	FILE *file;

	path = getenv("MAIL_TEST_NOTES");
	if (path == NULL)
		return;
	file = fopen(path, "a");
	if (file == NULL)
		return;
	fprintf(file, "%s\t%s\t%s\t%s\t%s\n", kind, one != NULL ? one : "", two != NULL ? two : "",
		three != NULL ? three : "", four != NULL ? four : "");
	fclose(file);
}

int kl_system_notify(struct kl_system *system, const struct kl_notification *notification, uint32_t *request)
{
	(void)system;
	(void)request;
	stub_note("N", notification->app, notification->title, notification->body, "");
	return 0;
}
int kl_system_mail_arrived(struct kl_system *system, const struct kl_mail_arrival *arrival, uint32_t *request)
{
	(void)system;
	(void)request;
	stub_note("A", arrival->account, arrival->from, arrival->subject, arrival->code);
	return 0;
}
int kl_system_take_notify_event(struct kl_system *system, struct kl_notify_event *event)
{
	(void)system;
	if (stub_pressed == 0)
		return 0;
	stub_pressed = 0;
	memset(event, 0, sizeof(*event));
	event->kind = KL_NOTIFY_ACTIVATED;
	return 1;
}
struct kl_settings *kl_settings_open(struct wl_display *display, const char *app) { (void)display; (void)app; return calloc(1U, sizeof(struct kl_settings)); }
void kl_settings_close(struct kl_settings *settings) { free(settings); }
int kl_settings_dispatch(struct kl_settings *settings) { (void)settings; return 0; }
int kl_settings_get_int(const struct kl_settings *settings, const char *key, int fallback) { (void)settings; (void)key; return fallback; }

/* Kills the resident at a point of a send's record MAIL_TEST_STOP names. */
void mail_send_test_stop(const char *tag)
{
	const char *stop;

	stop = getenv("MAIL_TEST_STOP");
	if (stop != NULL && strcmp(stop, tag) == 0)
		(void)raise(SIGKILL);
}
EOF2

KEILAND="$ROOT/userland/desktop/libkeiland"
ONLINE="$ROOT/userland/desktop/libonline"
MAIL="$ROOT/userland/desktop/mailsync"
MAILER="$ROOT/userland/desktop/mailer"
FLAGS="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -I$ROOT -I$ROOT/apps/keiland/include -I$OUT/shim"

# The parts both programs share.  include/libc is searched last: only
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
for unit in mailbox waiting stage change graph graph-read graph-fetch graph-write graph-send graph-attach graph-json \
	gmail gmail-fetch gmail-json gmail-known gmail-read gmail-send gmail-write main round arrive tidy fetch draft local; do
	build_one "$unit" "$MAIL/$unit.c"
done
build_one send "$MAIL/send.c" -DMAIL_SEND_TEST_HOOKS
build_one services "$ROOT/tests/mail-daemon-services.c"
build_one mail-keep "$MAIL/keep.c"
for unit in compose mime jis code parts; do
	build_one "$unit" "$MAILER/$unit.c"
done
build_one stubs "$OUT/arrive-stubs.c"

SHARED=""
for unit in platform connection control keep daemon leave db json words stall detail sync-core sync queue queue-run \
	tls http accounts session mjson online-account answer secret protocol sha2 mailbox waiting send stage change graph graph-read \
	graph-fetch graph-write graph-send graph-attach graph-json gmail gmail-fetch gmail-json gmail-known gmail-read gmail-send gmail-write \
	mime jis code parts main round arrive tidy services stubs fetch draft local mail-keep compose; do
	SHARED="$SHARED $OUT/obj/$unit.o"
done
# shellcheck disable=SC2086
"$CC" -pthread $SHARED -o "$OUT/mailsync" -lssl -lcrypto

"$CC" $FLAGS -idirafter "$ROOT/include/libc" -pthread \
	"$ROOT/tests/mail-arrive-host-test.c" \
	"$OUT/obj/control.o" "$OUT/obj/db.o" "$OUT/obj/json.o" "$OUT/obj/words.o" "$OUT/obj/stall.o" "$OUT/obj/detail.o" \
	"$OUT/obj/sync-core.o" "$OUT/obj/queue.o" "$OUT/obj/mjson.o" "$OUT/obj/mailbox.o" "$OUT/obj/waiting.o" "$OUT/obj/sha2.o" \
	-o "$OUT/mail-arrive-host-test" -lcrypto

RUN=$(mktemp -d "$OUT/r.XXXXXX")
mkdir -p "$RUN/certs" "$RUN/bin" "$ROOT/build/tmp"
# The control socket's path has to be short.
HOMES=$(mktemp -d "$ROOT/build/tmp/a.XXX")
online_fake_certs "$RUN/certs"

# The program a pressed notification starts is found on the PATH.
printf '#!/bin/sh\n: > "%s/mailer.started"\n' "$RUN" > "$RUN/bin/mailer"
chmod +x "$RUN/bin/mailer"

printf '{"folders":[]}\n' > "$RUN/data.json"
online_fake_start_server "$ROOT" "$RUN/certs/server.pem" "$RUN/certs/server.key" \
	"$RUN/svc.port" "$RUN/svc.ctrl" "graph_mail" "$RUN/data.json" "$RUN/server.log"
SVC_PORT=$(online_fake_wait_file "$RUN/svc.port")
CTRL_PORT=$(online_fake_wait_file "$RUN/svc.ctrl")

failures=0
if ! PATH="$RUN/bin:$PATH" timeout 600 "$OUT/mail-arrive-host-test" \
	"$OUT/mailsync" "$OUT/accountd-fake" "$HOMES" \
	"$SVC_PORT" "$CTRL_PORT" "$RUN/certs/ca.pem" "$RUN/daemon.log" "$RUN" > "$OUT/run.log" 2>&1; then
	failures=$((failures + 1))
fi
cat "$OUT/run.log"

# No subject, sender, address, token or sign-in code may be in any log.
if grep -q -E 'SECRET_SUBJECT_91|SECRET_SENDER_94|secret93@example\.com|MB_TOK_SECRET|Q7ZK9X|BIG7Q2|OLD4X9' \
	"$OUT/run.log" "$RUN/server.log" "$RUN/daemon.log"; then
	echo "log confidentiality check failed"
	failures=$((failures + 1))
fi

# Outside the table, the bodies and the window's own files, none of the words
# of a message are kept; a sign-in code is in no file but its body.
leaked=$(grep -r -l -E 'SECRET_SUBJECT_91|SECRET_SENDER_94' "$HOMES" 2>/dev/null |
	grep -v -E '/(body|payload|incoming)/|/data\.db$' || true)
if [ -n "$leaked" ]; then
	echo "words of a message are kept in: $leaked"
	failures=$((failures + 1))
fi
leaked=$(grep -r -l -E 'Q7ZK9X|BIG7Q2|OLD4X9' "$HOMES" 2>/dev/null | grep -v '/body/' || true)
if [ -n "$leaked" ]; then
	echo "a sign-in code is kept in: $leaked"
	failures=$((failures + 1))
fi
left=$(find "$HOMES" -name '.arrive-*' 2>/dev/null)
if [ -n "$left" ]; then
	echo "a file of the arrival is left: $left"
	failures=$((failures + 1))
fi

if [ "$failures" -ne 0 ]; then
	echo "mail-arrive: FAIL ($failures)"
	exit 1
fi
echo "mail-arrive: PASS"
