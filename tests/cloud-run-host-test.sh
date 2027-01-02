#!/bin/sh
# Builds and runs tests/cloud-run-host-test.c: the cloudsync daemon (run.c,
# main.c and the parts it puts together) over tests/cloud-kernel-fake.c,
# against accountd-fake and the fake OneDrive and Google Drive.
#
#   sh tests/cloud-run-host-test.sh OUTDIR
#
# The part shared with the control's test is tests/cloud-daemon-driver.c.
# The daemon and the test are one program: with --daemon it is the daemon,
# taking a program's file operations from its standard input.  The last line
# is "cloud-run: PASS" or "cloud-run: FAIL (number)".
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
TIME_DIV=${CLOUD_RUN_TIME_DIV:-120}
SANITIZE=${CLOUD_RUN_SANITIZE:-address,undefined}
# tests/cloud-control-host-test.sh runs this one with its own test program.
NAME=${CLOUD_DAEMON_TEST:-cloud-run}

. "$ROOT/tests/online-fake.sh"
trap online_fake_stop_all EXIT

sh "$ROOT/tests/accountd-fake.sh" "$OUT" > "$OUT/fake-build.log" || exit 2

mkdir -p "$OUT/shim/crypto" "$OUT/shim/ssl" "$OUT/shim/uapi"
for header in crypto err x509 evp; do
	printf '#include <openssl/%s.h>\n' "$header" > "$OUT/shim/crypto/$header.h"
done
printf '#include <openssl/ssl.h>\n' > "$OUT/shim/ssl/ssl.h"
printf '#include <sys/ioctl.h>\n' > "$OUT/shim/uapi/ioctl.h"
printf '#include "%s/include/uapi/userfs.h"\n' "$ROOT" > "$OUT/shim/uapi/userfs.h"
cat > "$OUT/shim/wayland-client.h" <<'STUB'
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
STUB

cat > "$OUT/daemon-host-stubs.c" <<'STUB'
#include <keiland/keiland_settings.h>
#include <keiland/keiland_system.h>
#include <wayland-client.h>
#include <stdlib.h>
#include <string.h>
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
struct kl_settings *kl_settings_open(struct wl_display *display, const char *app) { static char one; (void)display; (void)app; return (struct kl_settings *)&one; }
void kl_settings_close(struct kl_settings *settings) { (void)settings; }
int kl_settings_dispatch(struct kl_settings *settings) { (void)settings; return 0; }
int kl_settings_get_int(const struct kl_settings *settings, const char *key, int fallback) { const char *language = getenv("CLOUD_RUN_LANG"); (void)settings; if (language != NULL && strcmp(key, "ui.language") == 0) return atoi(language); return fallback; }
STUB

KEILAND="$ROOT/userland/desktop/libkeiland"
ONLINE="$ROOT/userland/desktop/libonline"
CLOUD="$ROOT/userland/desktop/cloudsync"
FLAGS="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -fno-sanitize-recover=all -fsanitize=$SANITIZE -I$ROOT -I$ROOT/apps/keiland/include -I$OUT/shim"

"$CC" $FLAGS -D_GNU_SOURCE -c "$KEILAND/platform/platform-posix.c" -o "$OUT/platform-posix.o"
"$CC" $FLAGS -D_GNU_SOURCE -c "$KEILAND/online-account/connection.c" -o "$OUT/connection.o"
"$CC" $FLAGS -D_GNU_SOURCE -include "$ROOT/tests/accountd-peer-host.h" -c "$ONLINE/control.c" -o "$OUT/control.o"
"$CC" $FLAGS ${CLOUD_KEEP_FLAGS:-} -D_GNU_SOURCE -c "$ONLINE/keep.c" -o "$OUT/keep.o"

# The translations, read from the catalog of this tree.
mkdir -p "$OUT/data/keiland/locale/ja"
cp "$ROOT/userland/desktop/locale/ja/cloudsync.tr" "$OUT/data/keiland/locale/ja/"
"$CC" $FLAGS -D_GNU_SOURCE -DKEILAND_DATADIR="\"$OUT/data\"" -c "$KEILAND/translate.c" -o "$OUT/translate.o"
"$CC" $FLAGS -Dmain=cloudsync_main -c "$CLOUD/main.c" -o "$OUT/main.o"
# The stream asks who its peer is; its times are the stream test's to shorten.
"$CC" $FLAGS -pthread -D_GNU_SOURCE -include "$ROOT/tests/accountd-peer-host.h" ${CLOUD_STREAM_FLAGS:-} -c "$CLOUD/stream.c" -o "$OUT/stream.o"
"$CC" $FLAGS -pthread -D_GNU_SOURCE ${CLOUD_STREAM_FLAGS:-} -c "$CLOUD/stream-serve.c" -o "$OUT/stream-serve.o"

"$CC" $FLAGS -pthread -Wl,--wrap=cl_tree_each ${CLOUD_STREAM_LINK:-} \
	-DOL_DAEMON_TIME_DIV="${TIME_DIV}LL" -DCL_STORE_TEST_HOOKS -DCL_MOUNT_TEST_HOOKS \
	"$ROOT/tests/$NAME-host-test.c" \
	"$ROOT/tests/cloud-daemon-driver.c" \
	"$ROOT/tests/cloud-kernel-fake.c" \
	"$ROOT/tests/cloudsync-services.c" \
	"$OUT/main.o" "$OUT/stream.o" "$OUT/stream-serve.o" \
	"$CLOUD/run.c" "$CLOUD/control.c" "$CLOUD/local.c" "$CLOUD/leave.c" "$CLOUD/account.c" "$CLOUD/engine.c" "$CLOUD/store.c" "$CLOUD/tree.c" "$CLOUD/arena.c" "$CLOUD/order.c" \
	"$CLOUD/item.c" "$CLOUD/ranges.c" "$CLOUD/hash.c" "$CLOUD/names.c" "$CLOUD/digest.c" \
	"$CLOUD/fetch.c" "$CLOUD/mount-read.c" "$CLOUD/mount-write.c" "$CLOUD/numbers.c" \
	"$CLOUD/onedrive.c" "$CLOUD/onedrive-write.c" "$CLOUD/gdrive.c" "$CLOUD/upload.c" \
	"$ONLINE/db.c" "$ONLINE/json.c" "$ONLINE/words.c" "$ONLINE/stall.c" "$ONLINE/detail.c" \
	"$ONLINE/sync-core.c" "$ONLINE/queue.c" "$ONLINE/pending.c" "$ONLINE/link.c" \
	"$ONLINE/daemon.c" "$ONLINE/leave.c" "$OUT/control.o" "$OUT/keep.o" \
	"$ONLINE/sync.c" "$ONLINE/queue-run.c" "$ONLINE/tls.c" "$ONLINE/http.c" "$ONLINE/accounts.c" "$ONLINE/session.c" \
	"$ROOT/userland/desktop/mediastorage/json.c" \
	"$KEILAND/online-account/online-account.c" "$OUT/connection.o" "$OUT/translate.o" \
	"$KEILAND/online-account/answer.c" "$KEILAND/online-account/secret.c" \
	"$ROOT/userland/desktop/accountd/protocol.c" "$OUT/platform-posix.o" \
	"$OUT/daemon-host-stubs.c" \
	-o "$OUT/$NAME-host-test" -lssl -lcrypto

RUN=$(mktemp -d "$OUT/r.XXXXXX")
mkdir -p "$ROOT/build/tmp" "$RUN/certs"
# The control socket's path must fit a socket's name, however long the tree's
# is, or the daemon ends at its start and every wait of the test runs out.  The
# homes must be absolute, so the test runs beside them and names them through
# the current directory.
cd "$ROOT/build/tmp"
HOMES=/proc/self/cwd/$(mktemp -d r.XXX)
online_fake_certs "$RUN/certs"
printf '{}\n' > "$RUN/data.json"
online_fake_start_server "$ROOT" "$RUN/certs/server.pem" "$RUN/certs/server.key" \
	"$RUN/graph.port" "$RUN/graph.ctrl" "graph_drive" "$RUN/data.json" "$RUN/server-graph.log"
online_fake_start_server "$ROOT" "$RUN/certs/server.pem" "$RUN/certs/server.key" \
	"$RUN/google.port" "$RUN/google.ctrl" "gdrive" "$RUN/data.json" "$RUN/server-google.log"
GRAPH_PORT=$(online_fake_wait_file "$RUN/graph.port")
GRAPH_CTRL=$(online_fake_wait_file "$RUN/graph.ctrl")
GOOGLE_PORT=$(online_fake_wait_file "$RUN/google.port")
GOOGLE_CTRL=$(online_fake_wait_file "$RUN/google.ctrl")

failures=0
if ! timeout "${CLOUD_RUN_LIMIT:-900}" "$OUT/$NAME-host-test" "$OUT/accountd-fake" "$HOMES" "$RUN/certs/ca.pem" \
	"$GRAPH_PORT" "$GRAPH_CTRL" "$GOOGLE_PORT" "$GOOGLE_CTRL" > "$OUT/run.log" 2>&1; then
	failures=$((failures + 1))
fi
cat "$OUT/run.log"

if grep -q -E 'WARNING: ThreadSanitizer|ERROR: AddressSanitizer|ERROR: LeakSanitizer|runtime error:' "$OUT/run.log"; then
	echo "sanitizer report detected"
	failures=$((failures + 1))
fi

# The daemon's messages are in run.log: its files are named zq-*.
if grep -q -E 'zq-|TOK_SECRET|alice@example\.com|bob@example\.com' "$OUT/run.log"; then
	echo "a log holds a name, an address or a token"
	failures=$((failures + 1))
fi

if [ "$failures" -ne 0 ]; then
	echo "$NAME: FAIL ($failures)"
	exit 1
fi
echo "$NAME: PASS"
