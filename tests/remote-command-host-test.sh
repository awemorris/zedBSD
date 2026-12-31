#!/bin/sh
# Builds and runs tests/remote-command-host-test.c: the remotefiles command
# (userland/desktop/remotefiles/command.c and client.c) with the real parent and
# children (remotefilesd), a fake server (tests/remote-backend-fake.c) behind
# questions and a fake kernel (tests/cloud-kernel-fake.c).  Once with the
# address and undefined behaviour sanitizers and once with the thread
# sanitizer.  The command's waits are the real ones; those of the parent and
# its children are a tenth.  Before it, tests/remote-command-client-test.c:
# when the client reads the list again, at times the test says.  One item runs
# against a parent that tells its status only once (control.c built with a
# pause of an hour).
#
#   sh tests/remote-command-host-test.sh [OUTDIR]
#
# OUTDIR is build/tmp/remote-command of the tree when it is not given.  The last
# line is "remote-command: PASS" or "remote-command: FAIL (number)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUTDIR=${1:-$ROOT/build/tmp/remote-command}
mkdir -p "$OUTDIR"
OUT=$(cd "$OUTDIR" && pwd -P)
TMPDIR=$OUT
export TMPDIR
CC=${CC:-cc}

mkdir -p "$OUT/shim/uapi"
printf '#include <sys/ioctl.h>\n' > "$OUT/shim/uapi/ioctl.h"
printf '#include "%s/include/uapi/userfs.h"\n' "$ROOT" > "$OUT/shim/uapi/userfs.h"

DIR=$ROOT/userland/desktop/remotefiles
ONLINE=$ROOT/userland/desktop/libonline
INCLUDES="-I$ROOT -I$ROOT/apps/keiland/include"
FLAGS="-std=c17 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -g -O1 -pthread"
JSON="$ONLINE/json.c $ROOT/userland/desktop/mediastorage/json.c"
COMMAND="$DIR/main.c $DIR/command.c $DIR/client.c $DIR/words.c $DIR/servers.c $DIR/names.c $DIR/target.c
	$ROOT/tests/remotefiles-window-none.c"
DAEMON="$DIR/daemon-main.c $DIR/daemon.c $DIR/children.c $DIR/requests.c $DIR/words.c $DIR/child.c
	$DIR/servers.c $DIR/wire.c $DIR/names.c $DIR/target.c $DIR/mount.c $DIR/folder.c $DIR/server.c $DIR/work.c
	$DIR/node.c $DIR/call.c $DIR/content.c $DIR/cache.c $DIR/cache-map.c $DIR/units.c $DIR/edit.c $DIR/change.c
	$DIR/change-send.c $DIR/change-file.c $DIR/change-units.c $DIR/change-reconcile.c $DIR/edit-hash.c $ROOT/userland/base/libcrypto/cryc-sha2.c
	$ROOT/userland/base/libcrypto/cryc-util.c"
FAKES="$ROOT/tests/remote-command-fakes.c $ROOT/tests/remote-backend-fake.c $ROOT/tests/cloud-kernel-fake.c"

# Builds the three programs with one sanitizer.  control.c asks the kernel who
# is at the other end, which the shim header gives on this system.
build() {
	name=$1
	sanitizer=$2
	# shellcheck disable=SC2086
	"$CC" $FLAGS $sanitizer $INCLUDES -D_GNU_SOURCE -include "$ROOT/tests/accountd-peer-host.h" -c "$ONLINE/control.c" -o "$OUT/control-$name.o"
	# shellcheck disable=SC2086
	"$CC" $FLAGS $sanitizer $INCLUDES $COMMAND $JSON "$OUT/control-$name.o" -D_GNU_SOURCE "$ROOT/tests/remote-command-heap.c" \
		-Wl,--wrap=free,--wrap=realloc -o "$OUT/remotefiles-$name"
	# shellcheck disable=SC2086
	"$CC" $FLAGS $sanitizer $INCLUDES -I"$OUT/shim" -DRF_TIME_DIV=10LL -Wl,--wrap=rf_mount_busy \
		$DAEMON $FAKES $JSON "$OUT/control-$name.o" -o "$OUT/remotefilesd-$name"
	# A parent that holds every status after the first back for an hour.
	# shellcheck disable=SC2086
	"$CC" $FLAGS $sanitizer -I"$OUT/still" $INCLUDES -D_GNU_SOURCE -include "$ROOT/tests/accountd-peer-host.h" -c "$ONLINE/control.c" -o "$OUT/control-still-$name.o"
	# shellcheck disable=SC2086
	"$CC" $FLAGS $sanitizer $INCLUDES -I"$OUT/shim" -DRF_TIME_DIV=10LL -Wl,--wrap=rf_mount_busy \
		$DAEMON $FAKES $JSON "$OUT/control-still-$name.o" -o "$OUT/remotefilesd-still-$name"
	# shellcheck disable=SC2086
	"$CC" $FLAGS $sanitizer $INCLUDES -D_GNU_SOURCE "$ROOT/tests/remote-command-host-test.c" "$DIR/words.c" $JSON -o "$OUT/driver-$name" -lutil
	# The client alone, with a watch and a time of the test's.
	# shellcheck disable=SC2086
	"$CC" $FLAGS $sanitizer $INCLUDES -D_GNU_SOURCE "$ROOT/tests/remote-command-client-test.c" "$DIR/client.c" \
		"$DIR/words.c" "$DIR/servers.c" "$DIR/names.c" "$DIR/target.c" $JSON -o "$OUT/client-$name"
}

mkdir -p "$OUT/still/userland/desktop/libonline"
sed 's/^\(#define OL_CONTROL_WATCH_COALESCE_MS\).*/\1 3600000LL/' "$ONLINE/control.h" >"$OUT/still/userland/desktop/libonline/control.h"
grep -q '3600000LL' "$OUT/still/userland/desktop/libonline/control.h"

build asan "-fsanitize=address,undefined -fno-sanitize-recover=all"
build tsan "-fsanitize=thread"

mkdir -p "$ROOT/build/tmp"
failed=0
for kind in asan tsan; do
	# The control socket's path has to be short.
	RUN=$(mktemp -d "$ROOT/build/tmp/m.XXX")
	if ! TSAN_OPTIONS=halt_on_error=1 timeout 60 "$OUT/client-$kind" "$RUN"; then
		failed=$((failed + 1))
	fi
	RUN=$(mktemp -d "$ROOT/build/tmp/m.XXX")
	if ! TSAN_OPTIONS=halt_on_error=1 timeout 300 "$OUT/driver-$kind" "$RUN" "$OUT/remotefiles-$kind" "$OUT/remotefilesd-$kind" "$OUT/remotefilesd-still-$kind"; then
		failed=$((failed + 1))
	fi
done

if [ "$failed" -ne 0 ]; then
	echo "remote-command: FAIL ($failed)"
	exit 1
fi
echo "remote-command: PASS"
