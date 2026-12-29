#!/bin/sh
# Builds and runs tests/userfs-check-host-test.c against src/kern/fs/userfs-check.c
# with every host compiler found (gcc, clang) in both -m64 and -m32 modes,
# verifying UAPI layout with -Wpadded and running the unit and fuzz suite under
# AddressSanitizer and UndefinedBehaviorSanitizer.
#
#   sh tests/userfs-check-host-test.sh
#
# USERFS_CHECK_SOURCE names an alternate userfs-check.c (used by the mutation script).
# Nothing is removed: each run creates a new directory under build/tmp.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$ROOT" || exit 1

SOURCE=${USERFS_CHECK_SOURCE:-src/kern/fs/userfs-check.c}
MIN_CHECKS=1000500

mkdir -p build/tmp
WORK=$(mktemp -d "$ROOT/build/tmp/userfs-check.XXXXXX")
echo "work directory: $WORK"

if [ ! -f include/uapi/userfs.h ] || [ ! -f "$SOURCE" ]; then
	echo "FAIL: missing include/uapi/userfs.h or $SOURCE"
	echo "checks: 0"
	echo "userfs-check-host-test.sh: FAIL"
	exit 1
fi

cat >"$WORK/abi-native.c" <<'ABI_EOF'
#include <stddef.h>
#include <stdint.h>
#include <uapi/userfs.h>

_Static_assert(sizeof(struct userfs_attr) == 80U, "userfs_attr size");
_Static_assert(sizeof(struct userfs_request) == 160U, "userfs_request size");
_Static_assert(sizeof(struct userfs_reply) == 128U, "userfs_reply size");
_Static_assert(sizeof(struct userfs_entry) == 32U, "userfs_entry size");
_Static_assert(sizeof(struct userfs_mount) == 96U, "userfs_mount size");
_Static_assert(sizeof(struct userfs_buffer) == 16U, "userfs_buffer size");
_Static_assert(sizeof(struct userfs_fill) == 32U, "userfs_fill size");
_Static_assert(sizeof(struct userfs_space) == 40U, "userfs_space size");

_Static_assert(offsetof(struct userfs_attr, node) == 0U, "attr.node");
_Static_assert(offsetof(struct userfs_attr, size) == 8U, "attr.size");
_Static_assert(offsetof(struct userfs_attr, blocks) == 16U, "attr.blocks");
_Static_assert(offsetof(struct userfs_attr, atime) == 24U, "attr.atime");
_Static_assert(offsetof(struct userfs_attr, mtime) == 32U, "attr.mtime");
_Static_assert(offsetof(struct userfs_attr, ctime) == 40U, "attr.ctime");
_Static_assert(offsetof(struct userfs_attr, atime_nsec) == 48U, "attr.atime_nsec");
_Static_assert(offsetof(struct userfs_attr, mtime_nsec) == 52U, "attr.mtime_nsec");
_Static_assert(offsetof(struct userfs_attr, ctime_nsec) == 56U, "attr.ctime_nsec");
_Static_assert(offsetof(struct userfs_attr, mode) == 60U, "attr.mode");
_Static_assert(offsetof(struct userfs_attr, nlink) == 64U, "attr.nlink");
_Static_assert(offsetof(struct userfs_attr, flags) == 68U, "attr.flags");
_Static_assert(offsetof(struct userfs_attr, reserved) == 72U, "attr.reserved");

_Static_assert(offsetof(struct userfs_request, size) == 0U, "request.size");
_Static_assert(offsetof(struct userfs_request, kind) == 4U, "request.kind");
_Static_assert(offsetof(struct userfs_request, id) == 8U, "request.id");
_Static_assert(offsetof(struct userfs_request, node) == 16U, "request.node");
_Static_assert(offsetof(struct userfs_request, node2) == 24U, "request.node2");
_Static_assert(offsetof(struct userfs_request, content) == 32U, "request.content");
_Static_assert(offsetof(struct userfs_request, offset) == 40U, "request.offset");
_Static_assert(offsetof(struct userfs_request, length) == 48U, "request.length");
_Static_assert(offsetof(struct userfs_request, flags) == 56U, "request.flags");
_Static_assert(offsetof(struct userfs_request, mode) == 60U, "request.mode");
_Static_assert(offsetof(struct userfs_request, name_offset) == 64U, "request.name_offset");
_Static_assert(offsetof(struct userfs_request, name_length) == 68U, "request.name_length");
_Static_assert(offsetof(struct userfs_request, name2_offset) == 72U, "request.name2_offset");
_Static_assert(offsetof(struct userfs_request, name2_length) == 76U, "request.name2_length");
_Static_assert(offsetof(struct userfs_request, attr) == 80U, "request.attr");

_Static_assert(offsetof(struct userfs_reply, size) == 0U, "reply.size");
_Static_assert(offsetof(struct userfs_reply, error) == 4U, "reply.error");
_Static_assert(offsetof(struct userfs_reply, id) == 8U, "reply.id");
_Static_assert(offsetof(struct userfs_reply, descriptor) == 16U, "reply.descriptor");
_Static_assert(offsetof(struct userfs_reply, flags) == 20U, "reply.flags");
_Static_assert(offsetof(struct userfs_reply, reserved) == 24U, "reply.reserved");
_Static_assert(offsetof(struct userfs_reply, attr) == 32U, "reply.attr");
_Static_assert(offsetof(struct userfs_reply, replaced) == 112U, "reply.replaced");
_Static_assert(offsetof(struct userfs_reply, replaced_nlink) == 120U, "reply.replaced_nlink");
_Static_assert(offsetof(struct userfs_reply, reserved2) == 124U, "reply.reserved2");

_Static_assert(offsetof(struct userfs_entry, position) == 0U, "entry.position");
_Static_assert(offsetof(struct userfs_entry, node) == 8U, "entry.node");
_Static_assert(offsetof(struct userfs_entry, size) == 16U, "entry.size");
_Static_assert(offsetof(struct userfs_entry, type) == 20U, "entry.type");
_Static_assert(offsetof(struct userfs_entry, name_offset) == 24U, "entry.name_offset");
_Static_assert(offsetof(struct userfs_entry, name_length) == 28U, "entry.name_length");

_Static_assert(offsetof(struct userfs_mount, version) == 0U, "mount.version");
_Static_assert(offsetof(struct userfs_mount, flags) == 4U, "mount.flags");
_Static_assert(offsetof(struct userfs_mount, directory) == 8U, "mount.directory");
_Static_assert(offsetof(struct userfs_mount, reserved) == 12U, "mount.reserved");
_Static_assert(offsetof(struct userfs_mount, features) == 16U, "mount.features");
_Static_assert(offsetof(struct userfs_mount, name) == 24U, "mount.name");
_Static_assert(offsetof(struct userfs_mount, reserved2) == 56U, "mount.reserved2");

_Static_assert(offsetof(struct userfs_buffer, address) == 0U, "buffer.address");
_Static_assert(offsetof(struct userfs_buffer, length) == 8U, "buffer.length");
_Static_assert(offsetof(struct userfs_buffer, reserved) == 12U, "buffer.reserved");

_Static_assert(offsetof(struct userfs_fill, content) == 0U, "fill.content");
_Static_assert(offsetof(struct userfs_fill, offset) == 8U, "fill.offset");
_Static_assert(offsetof(struct userfs_fill, length) == 16U, "fill.length");
_Static_assert(offsetof(struct userfs_fill, address) == 24U, "fill.address");

_Static_assert(offsetof(struct userfs_space, block_size) == 0U, "space.block_size");
_Static_assert(offsetof(struct userfs_space, blocks) == 8U, "space.blocks");
_Static_assert(offsetof(struct userfs_space, blocks_free) == 16U, "space.blocks_free");
_Static_assert(offsetof(struct userfs_space, nodes) == 24U, "space.nodes");
_Static_assert(offsetof(struct userfs_space, nodes_free) == 32U, "space.nodes_free");

_Static_assert(((USERFS_IOC_MOUNT >> 16) & 0x1fffUL) == sizeof(struct userfs_mount), "IOC_MOUNT size");
_Static_assert(((USERFS_IOC_RECEIVE >> 16) & 0x1fffUL) == sizeof(struct userfs_buffer), "IOC_RECEIVE size");
_Static_assert(((USERFS_IOC_REPLY >> 16) & 0x1fffUL) == sizeof(struct userfs_buffer), "IOC_REPLY size");
_Static_assert(((USERFS_IOC_FILL >> 16) & 0x1fffUL) == sizeof(struct userfs_fill), "IOC_FILL size");
_Static_assert(((USERFS_IOC_SPACE >> 16) & 0x1fffUL) == sizeof(struct userfs_space), "IOC_SPACE size");
ABI_EOF

printf '#include <stdint.h>\nint main(void) { return 0; }\n' >"$WORK/probe32.c"

ran=0
failed=0
min_seen=0

run_one() {
	cc=$1
	mode=$2
	tag="${cc}-${mode#-}"
	ran=$((ran + 1))

	if ! "$cc" "$mode" -std=c11 -pedantic -Wall -Wextra -Wpadded -Werror \
	    -DKERN_UAPI_NATIVE -Iinclude -fsyntax-only "$WORK/abi-native.c" \
	    >"$WORK/abi-$tag.log" 2>&1; then
		echo "$tag: FAIL (ABI check, see $WORK/abi-$tag.log)"
		failed=1
		return
	fi

	if ! "$cc" "$mode" -std=c11 -pedantic -O1 -g -Wall -Wextra -Wpadded -Werror \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -Iinclude -Isrc -c "$SOURCE" -o "$WORK/userfs-check-$tag.o" \
	    >"$WORK/build-src-$tag.log" 2>&1; then
		echo "$tag: FAIL (source build, see $WORK/build-src-$tag.log)"
		failed=1
		return
	fi

	if ! "$cc" "$mode" -std=c11 -pedantic -O1 -g -Wall -Wextra -Werror \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -Iinclude -Isrc -c tests/userfs-check-host-test.c -o "$WORK/test-$tag.o" \
	    >"$WORK/build-test-$tag.log" 2>&1; then
		echo "$tag: FAIL (test build, see $WORK/build-test-$tag.log)"
		failed=1
		return
	fi

	if ! "$cc" "$mode" -fsanitize=address,undefined -fno-sanitize-recover=all \
	    "$WORK/test-$tag.o" "$WORK/userfs-check-$tag.o" -o "$WORK/test-$tag" \
	    >"$WORK/link-$tag.log" 2>&1; then
		echo "$tag: FAIL (link, see $WORK/link-$tag.log)"
		failed=1
		return
	fi

	if grep -q 'warning:' "$WORK/abi-$tag.log" "$WORK/build-src-$tag.log" "$WORK/build-test-$tag.log"; then
		echo "$tag: FAIL (warning)"
		failed=1
		return
	fi

	if ! timeout 120 "$WORK/test-$tag" >"$WORK/run-$tag.log" 2>&1 </dev/null; then
		echo "$tag: FAIL (run, see $WORK/run-$tag.log)"
		grep -E '^FAIL|ERROR|runtime error' "$WORK/run-$tag.log" | head -5
		failed=1
		return
	fi

	checks=$(sed -n 's/^checks: //p' "$WORK/run-$tag.log" | tail -1)
	if [ -z "$checks" ] || [ "$checks" -lt "$MIN_CHECKS" ]; then
		echo "$tag: FAIL (checks=${checks:-0} < $MIN_CHECKS)"
		failed=1
		return
	fi

	if ! tail -1 "$WORK/run-$tag.log" | grep -q ': PASS$'; then
		echo "$tag: FAIL (missing PASS marker)"
		failed=1
		return
	fi

	if [ "$min_seen" -eq 0 ] || [ "$checks" -lt "$min_seen" ]; then
		min_seen=$checks
	fi

	echo "$tag: ok (checks: $checks)"
}

for cc in gcc clang; do
	command -v "$cc" >/dev/null 2>&1 || continue
	run_one "$cc" -m64
	if "$cc" -m32 -fsanitize=address,undefined "$WORK/probe32.c" -o "$WORK/probe32-$cc" \
	    >"$WORK/probe32-$cc.log" 2>&1 && "$WORK/probe32-$cc" >>"$WORK/probe32-$cc.log" 2>&1; then
		run_one "$cc" -m32
	else
		echo "NOTE: $cc -m32 with sanitizers is unavailable on this host; 64-bit only"
	fi
done

echo "checks: $min_seen"
if [ "$ran" -eq 0 ] || [ "$failed" -ne 0 ] || [ "$min_seen" -lt "$MIN_CHECKS" ]; then
	echo "userfs-check-host-test.sh: FAIL"
	exit 1
fi
echo "userfs-check-host-test.sh: PASS"
