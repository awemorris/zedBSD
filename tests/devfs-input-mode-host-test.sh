#!/bin/sh
# Builds and runs tests/devfs-input-mode-host-test.c against event_mode cut
# out of src/kern/dev/devfs.c and main_boot_graphical cut out of sessiond's
# main.c, from the top of the tree.  Last line: PASS or FAIL.
#
#   sh tests/devfs-input-mode-host-test.sh [WORKDIR]
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run.  CC (default clang) builds the test.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/devfs-input-mode.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
# Cuts a function's definition (from its return type line to the closing brace).
ROOT=$ROOT WORK=$WORK /usr/bin/python3 -I -c '
import os, re
def cut(path, head, out, prefix=""):
    s = open(os.path.join(os.environ["ROOT"], path)).read()
    m = re.search(r"^" + head + r"\(\n.*?^}\n", s, re.S | re.M)
    if m is None:
        raise SystemExit(path + ": definition not found")
    if prefix:
        d = re.search(r"^#define " + prefix + r"\s.*\n", s, re.M)
        if d is None:
            raise SystemExit(path + ": " + prefix + " not found")
        prefix = d.group(0)
    open(os.path.join(os.environ["WORK"], out), "w").write(prefix + m.group(0))
cut("src/kern/dev/devfs.c", r"static DEVFS_HIGH mode_t\nevent_mode", "event-mode.inc")
cut("userland/desktop/sessiond/main.c", r"static int\nmain_boot_graphical", "login.inc", "MAIN_LOGIN_SYSCTL")
' || { echo "FAIL (extract)"; exit 1; }
FLAGS="-std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -ffunction-sections -fdata-sections -I$ROOT/include -I$ROOT/src -I$ROOT -DHAL_ARCH_AMD64 -DHAL_BOARD_PCAT -DKERN_USER_ABI_LP64 -DO_EXEC=0x0003 -D_POSIX_C_SOURCE=200809L -include time.h"
: >"$WORK/build.log"
for f in "$ROOT/src/kern/boot.c" "$ROOT/src/kern/panic.c" \
    "$ROOT/tests/devfs-input-mode-host-test.c"; do
	if ! $CC $FLAGS -DEVENT_MODE_SOURCE="\"$WORK/event-mode.inc\"" -DLOGIN_SOURCE="\"$WORK/login.inc\"" \
	    -c "$f" -o "$WORK/$(basename "$f" .c).o" >>"$WORK/build.log" 2>&1; then
		echo "FAIL (build)"
		cat "$WORK/build.log"
		exit 1
	fi
done
if ! $CC -fsanitize=address,undefined -Wl,--gc-sections \
    "$WORK/boot.o" "$WORK/panic.o" "$WORK/devfs-input-mode-host-test.o" \
    -o "$WORK/test" >"$WORK/link.log" 2>&1; then
	echo "FAIL (link)"
	cat "$WORK/link.log"
	exit 1
fi
timeout 60 "$WORK/test"
