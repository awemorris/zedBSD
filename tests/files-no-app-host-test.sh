#!/bin/sh
# Checks when Files says that no application opens a file instead of
# showing its bytes in a terminal (info_unread cut out of ui-info.c), and
# that the pager it knows is the one the table of open-with.c ends with.
# Last line: files-no-app-host-test: PASS or FAIL.
#   sh tests/files-no-app-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/files-no-app}
FILES=$ROOT/userland/desktop/files
CC=${CC:-cc}
mkdir -p "$WORK" || exit 1

# The pager's command and the function.
awk '
	/^#define[[:space:]]+INFO_PAGER[[:space:]]/ { print }
	/^info_unread\($/ { print "static int"; on = 1 }
	on { print }
	on && /^}/ { exit }
' "$FILES/ui-info.c" >"$WORK/info-unread.inc"

# The last of the built-in ways has the same command.
command=$(sed -n 's/^#define[[:space:]]*INFO_PAGER[[:space:]]*\(".*"\)$/\1/p' "$FILES/ui-info.c")
if ! grep -qF "{ \"*\", \"Terminal (less)\", $command, NULL }" "$ROOT/userland/desktop/open-with/open-with.c"; then
	echo "files-no-app-host-test: FAIL (the pager of open-with.c is another)"
	exit 1
fi

if ! "$CC" -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$WORK" "$ROOT/tests/files-no-app-host-test.c" -o "$WORK/test"; then
	echo "files-no-app-host-test: FAIL (build)"
	exit 1
fi

timeout 60 "$WORK/test"
