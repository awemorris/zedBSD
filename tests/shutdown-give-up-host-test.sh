#!/bin/sh
# Builds tests/shutdown-give-up-host-test.c and runs its scenarios, once with
# the test's own page write-back and once with the kernel's
# (src/kern/vm/object-sync.c).
#
#   sh tests/shutdown-give-up-host-test.sh [WORKDIR]
#
# Built with the sanitizers.  TREE (default: the top of this tree) names the
# tree the kernel sources are read from; the mutation script points it at a
# mutated copy.  Every scenario runs even after one failed, each in a process
# of its own.
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/shutdown-give-up.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

# Cuts the kernel's test of a medium out of the disk layer.
awk '
/^int$/ { held = $0; next }
held != "" && /^disk_media_status\($/ { print held; printing = 1 }
{ held = "" }
printing { print }
printing && /^}/ { exit }
' "$TREE/src/kern/block/disk.c" > "$WORK/disk-media-status.inc"

# Builds one program: build NAME [MORE COMPILER ARGUMENTS...]
build() {
	name=$1
	shift
	"$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
	    -isystem "$("$CC" -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
	    -ffunction-sections -fdata-sections -Wl,--gc-sections \
	    -Wl,--wrap=shutdown_limit_begin \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -I"$WORK" -I"$TREE/include" -I"$TREE/include/libc" -I"$TREE/src" \
	    -I"$TREE/src/kern/vm" \
	    "$TREE/src/kern/shutdown.c" "$TREE/src/kern/vfs/mount.c" \
	    "$TREE/src/kern/vfs/shutdown-limit.c" \
	    "$TREE/src/kern/block/writeback.c" "$TREE/src/kern/block/io.c" \
	    "$ROOT/tests/shutdown-give-up-host-test.c" "$@" -lpthread \
	    -o "$WORK/$name" >"$WORK/$name.build.log" 2>&1
}

# Runs every scenario of one program: run NAME
run() {
	program=$1
	for name in $("$WORK/$program"); do
		if ASAN_OPTIONS=detect_leaks=0 timeout 60 "$WORK/$program" "$name" >"$WORK/$program.$name.log" 2>&1; then
			printf '%s %s\n' "$program" "$(tail -n 1 "$WORK/$program.$name.log")"
		else
			echo "$program $name: FAIL ($(grep -m 1 -E 'FAIL|ERROR|runtime error' "$WORK/$program.$name.log"))"
			failed=1
		fi
	done
}

failed=0
if build pass; then
	run pass
else
	echo "BUILD FAILED (see $WORK/pass.build.log)"
	failed=1
fi
if build objects -DGIVE_UP_REAL_OBJECTS "$TREE/src/kern/vm/object-sync.c"; then
	run objects
else
	echo "BUILD FAILED (see $WORK/objects.build.log)"
	failed=1
fi
if [ "$failed" -ne 0 ]; then
	echo "shutdown-give-up-host-test: FAIL"
	exit 1
fi
echo "shutdown-give-up-host-test: PASS"
