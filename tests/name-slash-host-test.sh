#!/bin/sh
# Builds tests/name-slash-host-test.c with the kernel sources it runs, with
# AddressSanitizer and UndefinedBehaviorSanitizer, and runs it with clang.
#
#   sh tests/name-slash-host-test.sh
#
# Run it from anywhere; it works from the root of its worktree.  Nothing is
# removed: each run makes a new directory under build/tmp for its binaries
# and logs.
# The last line is "name-slash-host-test.sh: PASS" or ": FAIL".
# Exit status: 0 pass, 1 fail.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$ROOT" || exit 1
mkdir -p build/tmp
WORK=$(mktemp -d "$ROOT/build/tmp/name-slash.XXXXXX") || exit 1
echo "work directory: $WORK"

fail()
{
	echo "name-slash-host-test.sh: FAIL"
	exit 1
}

command -v clang >/dev/null 2>&1 || { echo "clang: not found"; fail; }
RESOURCE=$(clang -print-resource-dir) || fail

set -- -std=gnu11 -O1 -g -ffreestanding -nostdinc -isystem "$RESOURCE/include" \
    -DKERN_UAPI_NATIVE -Iinclude -Iinclude/libc -Isrc -ffunction-sections -fdata-sections \
    -fsanitize=address,undefined -fno-sanitize-recover=undefined

objects=
for source in tests/name-slash-host-test.c src/kern/vfs/namei.c src/kern/vfs/inode.c \
    src/kern/vfs/file.c src/kern/proc/cred.c src/kern/net/unix-socket.c; do
	object="$WORK/$(basename "$source" .c).o"
	if ! timeout 300 clang "$@" -Wall -Wextra -Werror -c "$source" -o "$object" \
	    >>"$WORK/build.log" 2>&1; then
		echo "build: FAIL (see $WORK/build.log)"
		fail
	fi
	objects="$objects $object"
done

# The stand-ins that must never be reached are declared without types.
if ! timeout 300 clang -std=gnu11 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -c tests/name-slash-host-stubs.c \
    -o "$WORK/stubs.o" >>"$WORK/build.log" 2>&1; then
	echo "build: FAIL (see $WORK/build.log)"
	fail
fi

# $objects holds paths under $WORK, one word each.
if ! timeout 300 clang -fsanitize=address,undefined -Wl,--gc-sections \
    $objects "$WORK/stubs.o" -o "$WORK/test" >>"$WORK/build.log" 2>&1; then
	echo "link: FAIL (see $WORK/build.log)"
	fail
fi

if ! timeout 120 "$WORK/test" >"$WORK/run.log" 2>&1 </dev/null; then
	grep -E '^FAIL|ERROR|runtime error' "$WORK/run.log" | head -20
	tail -n 1 "$WORK/run.log"
	echo "full log: $WORK/run.log"
	fail
fi
tail -n 1 "$WORK/run.log"
echo "name-slash-host-test.sh: PASS"
