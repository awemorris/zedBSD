#!/bin/sh
# Builds tests/ps-state-wait-host-test.c, with the system device's class of a
# thread cut out of src/kern/dev/system-device.c, and runs it.
#
#   sh tests/ps-state-wait-host-test.sh [WORKDIR]
#
# TREE (default: the top of this tree) names the tree the sources under test
# are read from; the mutation script points it at a mutated copy and empties
# WERROR, as a broken copy may warn.  Nothing is
# removed: without a WORKDIR a new directory is made under build/tmp.  The
# last line is "ps-state-wait-host-test: PASS".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
CC=${CC:-clang}
WERROR=${WERROR--Werror}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/ps-state-wait.XXXXXX")}
mkdir -p "$WORK"

# Cuts the class of a thread out of the system device.
awk '
/^static unsigned$/ { held = $0; next }
held != "" && /^system_thread_class\($/ { print held; printing = 1 }
{ held = "" }
printing { print }
printing && /^}/ { exit }
' "$TREE/src/kern/dev/system-device.c" > "$WORK/system-thread-class.inc"

"$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
    -isystem "$("$CC" -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$WORK" -I"$TREE/include" -I"$ROOT/include" -I"$ROOT/include/libc" \
    -c "$ROOT/tests/ps-state-wait-class.c" -o "$WORK/class.o" || exit 1
"$CC" -std=c99 -O1 -g -Wall -Wextra $WERROR \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$TREE/include" -I"$ROOT/include" -I"$ROOT/userland/base/ps" \
    "$ROOT/tests/ps-state-wait-host-test.c" "$TREE/userland/base/ps/state.c" \
    "$WORK/class.o" -o "$WORK/ps-state-wait" || exit 1
"$WORK/ps-state-wait"
