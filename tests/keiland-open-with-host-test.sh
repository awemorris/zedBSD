#!/bin/sh
# Checks the ways to open a type of file (userland/desktop/open-with/open-with.c)
# against lists and a settings file of its own, under ASan+UBSan.
# Last line: keiland-open-with-host-test: PASS or FAIL.
#   sh tests/keiland-open-with-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/keiland-open-with}
CC=${CC:-cc}
mkdir -p "$WORK/inc/keiland" || exit 1
WORK=$(cd "$WORK" && pwd -P) || exit 1
RUN=$(mktemp -d "$WORK/run.XXXXXX") || exit 1
mkdir -p "$RUN/config/keiland" "$RUN/etc/keiland" "$RUN/bin" "$RUN/home/.config/keiland" || exit 1
printf '#!/bin/sh\n' >"$RUN/bin/pdfviewer" || exit 1
chmod +x "$RUN/bin/pdfviewer" || exit 1
printf '#!/bin/sh\n' >"$RUN/bin/music" || exit 1
chmod +x "$RUN/bin/music" || exit 1
cp "$ROOT"/include/libc/keiland/keiland*.h "$WORK/inc/keiland/" || exit 1

cd "$ROOT" || exit 1
L=userland/desktop/libkeiland
if ! "$CC" -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$WORK/inc" -I. -I$L -idirafter "$ROOT/include/libc" \
    -DKEILAND_SYSCONFDIR="\"$RUN/etc\"" -DKEILAND_BINDIR="\"$RUN/bin\"" \
    tests/keiland-open-with-host-test.c userland/desktop/open-with/open-with.c \
    $L/settings-app.c $L/settings-cache.c userland/desktop/settings-keys/settings-keys.c \
    -o "$WORK/test"; then
	echo "keiland-open-with-host-test: FAIL (build)"
	exit 1
fi

if HOME="$RUN/home" XDG_CONFIG_HOME="$RUN/config" timeout 60 "$WORK/test" "$RUN"; then
	echo "keiland-open-with-host-test: PASS"
	exit 0
fi
echo "keiland-open-with-host-test: FAIL"
exit 1
