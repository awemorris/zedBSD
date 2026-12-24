#!/bin/sh
# Builds and runs tests/settings-licenses-load-host-test.c against Settings' reading of the installed licenses
# (userland/desktop/settings/licenses-load.c and licenses.c) on the host.
#
#   sh tests/settings-licenses-load-host-test.sh [WORKDIR]
#
# Built with AddressSanitizer and UndefinedBehaviorSanitizer, all warnings errors.  WORKDIR defaults to
# build/tmp/settings-licenses-load and is reused (each run makes a new directory in it).  The last line is
# `settings-licenses-load-host-test: PASS` or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/settings-licenses-load}
CC=${CC:-cc}
SETTINGS=$ROOT/userland/desktop/settings
mkdir -p "$WORK"

SANITIZE="-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all"
"$CC" -std=gnu17 -D_GNU_SOURCE -Wall -Wextra -Werror $SANITIZE -I"$SETTINGS" -I"$ROOT/apps/keiland/include" \
	"$SETTINGS/licenses.c" "$SETTINGS/licenses-load.c" "$ROOT/userland/desktop/libkeiland/platform/thread-posix.c" \
	"$ROOT/tests/settings-licenses-load-host-test.c" -pthread -Wl,--wrap=readdir,--wrap=realloc,--wrap=strdup -o "$WORK/test"
ASAN_OPTIONS=detect_leaks=1 timeout 300 "$WORK/test" "$WORK"
