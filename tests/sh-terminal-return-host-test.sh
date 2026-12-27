#!/bin/sh
# Builds the zedBSD sh with the zedBSD line editor for the host and checks, on
# a pseudo terminal, that the terminal comes back to the shell after a command
# in the foreground whose standard input was redirected, that the shell takes
# the terminal back when another process group was left holding it, and that a
# read that fails says why before the shell ends, while Ctrl-D says nothing.
#
#   sh tests/sh-terminal-return-host-test.sh [SOURCE_ROOT [WORKDIR]]
#
# SOURCE_ROOT is the tree the sh and libedit sources come from (default this
# one), WORKDIR is where everything built goes (default
# build/tmp/sh-terminal-return).  Needs cc and python3 (PYTHON, or
# /usr/bin/python3).  The last line is `sh-terminal-return-host-test: PASS` or
# `FAIL`; exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=${1:-$ROOT}
WORK=${2:-$ROOT/build/tmp/sh-terminal-return}
CC=${CC:-cc}
mkdir -p "$WORK/shim/uapi" "$WORK/obj" "$WORK/run" || exit 2

# Stands in for the two zedBSD headers the host's libc does not have.
printf '#define KERN_CONSOLE_CLEAR 0\n' > "$WORK/shim/uapi/console.h"
printf '#include <stdio_ext.h>\n#define fpurge __fpurge\n' > "$WORK/shim/compat.h"

# Builds every source of the shell, and the line editor, into one binary.
objects=
for source in "$SRC"/userland/base/sh/*.c "$SRC/userland/base/libedit/readline.c"; do
	object=$WORK/obj/$(basename "$source" .c).o
	$CC -g -std=gnu11 -D_GNU_SOURCE -include stdio.h -include stddef.h \
		-include "$WORK/shim/compat.h" -I"$WORK/shim" \
		-I"$SRC/userland/base/libedit" -I"$SRC" \
		-c "$source" -o "$object" || { echo "build failed: $source"; exit 2; }
	objects="$objects $object"
done
$CC $objects -o "$WORK/sh" || { echo "link failed"; exit 2; }

# A read of standard input that fails once the file READ_FAILS names is there.
cat > "$WORK/read-fails.c" <<'EOT'
#define _GNU_SOURCE
#include <errno.h>
#include <stdlib.h>
#include <sys/syscall.h>
#include <unistd.h>

ssize_t
read(int descriptor, void *data, size_t size)
{
	const char *path = getenv("READ_FAILS");

	if (descriptor == 0 && path != NULL && access(path, F_OK) == 0) {
		errno = ENXIO;
		return -1;
	}
	return syscall(SYS_read, descriptor, data, size);
}
EOT
$CC -shared -fPIC -o "$WORK/read-fails.so" "$WORK/read-fails.c" || exit 2

cd "$WORK/run" || exit 2
timeout 300 "${PYTHON:-/usr/bin/python3}" -I "$ROOT/tests/sh-terminal-return-host-test.py" "$WORK/sh" "$WORK/read-fails.so"
if [ $? -ne 0 ]; then
	echo "sh-terminal-return-host-test: FAIL"
	exit 1
fi
echo "sh-terminal-return-host-test: PASS"
exit 0
