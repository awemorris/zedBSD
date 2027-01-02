#!/bin/sh
# Builds and runs tests/remote-daemon-host-test.c: the parent of Remote Files
# (userland/desktop/remotefiles/children.c and daemon.c) with children of the
# test's own, once with the address and undefined behaviour sanitizers and once
# with the thread sanitizer.  The waits of the parent are a tenth of the real
# ones.
#
#   sh tests/remote-daemon-host-test.sh [OUTDIR]
#
# OUTDIR is build/tmp/remote-daemon of the tree when it is not given.  The
# last line is "remote-daemon: PASS" or "remote-daemon: FAIL (number)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUTDIR=${1:-$ROOT/build/tmp/remote-daemon}
mkdir -p "$OUTDIR"
OUT=$(cd "$OUTDIR" && pwd -P)
TMPDIR=$OUT
export TMPDIR
CC=${CC:-cc}

DIR=$ROOT/userland/desktop/remotefiles
ONLINE=$ROOT/userland/desktop/libonline
INCLUDES="-I$ROOT -I$ROOT/apps/keiland/include"
FLAGS="-std=c17 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -g -O1 -DRF_TIME_DIV=10LL -pthread"

# Builds the test with one sanitizer.  control.c asks the kernel who is at the
# other end, which the shim header gives on this system.
build() {
	name=$1
	sanitizer=$2
	# shellcheck disable=SC2086
	"$CC" $FLAGS $sanitizer $INCLUDES -D_GNU_SOURCE -include "$ROOT/tests/accountd-peer-host.h" -c "$ONLINE/control.c" -o "$OUT/control-$name.o"
	# shellcheck disable=SC2086
	"$CC" $FLAGS $sanitizer $INCLUDES "$ROOT/tests/remote-daemon-host-test.c" \
		"$DIR/children.c" "$DIR/daemon.c" "$DIR/requests.c" "$DIR/words.c" "$DIR/servers.c" "$DIR/wire.c" "$DIR/names.c" \
		"$ONLINE/json.c" "$ROOT/userland/desktop/mediastorage/json.c" "$OUT/control-$name.o" -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=free,--wrap=strdup,--wrap=strndup,--wrap=execvp -o "$OUT/remote-daemon-$name"
}

build asan "-fsanitize=address,undefined -fno-sanitize-recover=all"
build tsan "-fsanitize=thread"

mkdir -p "$ROOT/build/tmp"
# The control socket's path must fit a socket's name however long the tree's
# is, so the test runs beside the homes and names them through the current
# directory.
cd "$ROOT/build/tmp"
failed=0
for kind in asan tsan; do
	RUN=/proc/self/cwd/$(mktemp -d r.XXX)
	if ! TSAN_OPTIONS=halt_on_error=1 timeout 300 "$OUT/remote-daemon-$kind" "$RUN"; then
		failed=$((failed + 1))
	fi
done

if [ "$failed" -ne 0 ]; then
	echo "remote-daemon: FAIL ($failed)"
	exit 1
fi
echo "remote-daemon: PASS"
