#!/bin/sh
# Mutation check of tests/userfs-check-host-test.c against src/kern/fs/userfs-check.c.
#
#   sh tests/userfs-check-host-test-mutations.sh
#
# Each mutation introduces one defect into a copy of src/kern/fs/userfs-check.c
# under build/tmp and requires the test suite to FAIL.  Any mutation whose
# target text is not found, that fails to build, or that survives fails the run.
# Nothing is removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$ROOT" || exit 1

SRC=$ROOT/src/kern/fs/userfs-check.c
mkdir -p build/tmp
WORK=$(mktemp -d "$ROOT/build/tmp/userfs-check-mut.XXXXXX")
echo "work directory: $WORK"

if [ ! -f "$SRC" ] || [ ! -f "$ROOT/tests/userfs-check-host-test.c" ]; then
	echo "FAIL: missing source or test file"
	echo "checks: 0"
	echo "userfs-check-host-test-mutations.sh: FAIL"
	exit 1
fi

CC=
for candidate in clang gcc; do
	if command -v "$candidate" >/dev/null 2>&1; then
		CC=$candidate
		break
	fi
done

if [ -z "$CC" ]; then
	echo "FAIL: no C compiler found"
	echo "checks: 0"
	echo "userfs-check-host-test-mutations.sh: FAIL"
	exit 1
fi

printf '#include <stdint.h>\nint main(void) { return 0; }\n' >"$WORK/probe32.c"
HAVE_M32=0
if "$CC" -m32 -fsanitize=address,undefined "$WORK/probe32.c" -o "$WORK/probe32" \
    >"$WORK/probe32.log" 2>&1 && "$WORK/probe32" >>"$WORK/probe32.log" 2>&1; then
	HAVE_M32=1
fi

build_and_run() {
	mode=$1
	src_file=$2
	out_dir=$3
	tag="${mode#-}"
	if ! "$CC" "$mode" -std=c11 -pedantic -O1 -g -Wall -Wextra -Werror \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -I"$ROOT/include" -I"$ROOT/src" \
	    "$ROOT/tests/userfs-check-host-test.c" "$src_file" \
	    -o "$out_dir/test-$tag" >"$out_dir/build-$tag.log" 2>&1; then
		return 2
	fi
	if timeout 120 "$out_dir/test-$tag" >"$out_dir/run-$tag.log" 2>&1 </dev/null; then
		return 0
	fi
	return 1
}

mkdir -p "$WORK/base"
build_and_run -m64 "$SRC" "$WORK/base"
base_rc=$?
if [ "$base_rc" -ne 0 ]; then
	echo "FAIL: unmutated 64-bit test failed (rc=$base_rc)"
	echo "checks: 0"
	echo "userfs-check-host-test-mutations.sh: FAIL"
	exit 1
fi

if [ "$HAVE_M32" -eq 1 ]; then
	build_and_run -m32 "$SRC" "$WORK/base"
	base32_rc=$?
	if [ "$base32_rc" -ne 0 ]; then
		echo "FAIL: unmutated 32-bit test failed (rc=$base32_rc)"
		echo "checks: 0"
		echo "userfs-check-host-test-mutations.sh: FAIL"
		exit 1
	fi
fi

survived=0
total=0

# mutate ID MODE OLD NEW: replaces the exact string OLD with NEW and requires FAIL.
mutate() {
	id=$1
	mode=$2
	old_text=$3
	new_text=$4
	total=$((total + 1))
	mkdir -p "$WORK/$id"

	if [ "$mode" = "-m32" ] && [ "$HAVE_M32" -ne 1 ]; then
		echo "$id: FAIL (-m32 unavailable to verify 32-bit mutation)"
		survived=$((survived + 1))
		return
	fi

	if ! SRC=$SRC OUT=$WORK/$id/userfs-check.c OLD=$old_text NEW=$new_text /usr/bin/python3 -I -c '
import os
src = open(os.environ["SRC"]).read()
old = os.environ["OLD"]
if old not in src:
    raise SystemExit(1)
out = src.replace(old, os.environ["NEW"], 1)
if out == src:
    raise SystemExit(1)
open(os.environ["OUT"], "w").write(out)
'; then
		echo "$id: DID NOT APPLY"
		survived=$((survived + 1))
		return
	fi

	build_and_run "$mode" "$WORK/$id/userfs-check.c" "$WORK/$id"
	rc=$?
	if [ "$rc" -eq 2 ]; then
		echo "$id: DID NOT BUILD (see $WORK/$id/build-${mode#-}.log)"
		survived=$((survived + 1))
	elif [ "$rc" -eq 0 ]; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED"
	fi
}

# M1: omit '/' check in userfs_check_name().
mutate M1 -m64 \
	"if (name[index] == '/' || name[index] == '\0')" \
	"if (name[index] == '\0')"

# M2: omit position check in userfs_check_entry().
mutate M2 -m64 \
	"if (header->position != position)
		return EIO;" \
	"if (0 && header->position != position)
		return EIO;"

# M3: omit uint64_t addition overflow check in userfs_check_range().
mutate M3 -m64 \
	"if (length > UINT64_MAX - offset)
		return EINVAL;" \
	"if (0 && length > UINT64_MAX - offset)
		return EINVAL;"

# M4: return ENOSYS directly instead of mapping it to EOPNOTSUPP.
mutate M4 -m64 \
	"case ENOSYS:
		return EOPNOTSUPP;" \
	"case ENOSYS:
		return ENOSYS;"

# M5: fail to strip set-id and sticky bits in userfs_attr_mode().
mutate M5 -m64 \
	"mode = (mode_t)(attr->mode & USERFS_MODE_VISIBLE_MASK);" \
	"mode = (mode_t)(attr->mode & USERFS_MODE_VALID_MASK);"

# M6: omit zero check on unused attr bytes in userfs_check_reply().
mutate M6 -m64 \
	"if (allows_attr == 0) {
		attr_zero = userfs_bytes_all_zero(&reply->attr, sizeof(reply->attr));
		if (attr_zero == 0)
			return EINVAL;
	}" \
	"if (0 && allows_attr == 0) {
		attr_zero = userfs_bytes_all_zero(&reply->attr, sizeof(reply->attr));
		if (attr_zero == 0)
			return EINVAL;
	}"

# M7: omit RENAME replaced == 0 && replaced_nlink != 0 check in userfs_check_reply().
mutate M7 -m64 \
	"if (reply->replaced == 0U && reply->replaced_nlink != 0U)
			return EINVAL;" \
	"if (0 && reply->replaced == 0U && reply->replaced_nlink != 0U)
			return EINVAL;"

# M8: omit unused descriptor == -1 check in userfs_check_reply().
mutate M8 -m64 \
	"if (reply->descriptor != -1)
			return EINVAL;" \
	"if (0 && reply->descriptor != -1)
			return EINVAL;"

# M9: omit available upper-bound check in userfs_check_entry().
mutate M9 -m64 \
	"if ((size_t)header->size > available)
		return EIO;" \
	"if (0 && (size_t)header->size > available)
		return EIO;"

# M10: omit leading '/' check in userfs_check_mount().
mutate M10 -m64 \
	"if (mount->name[0] == '/')
		return EINVAL;" \
	"if (0 && mount->name[0] == '/')
		return EINVAL;"

# M11: allow 0x20 (space) in userfs_check_mount().
mutate M11 -m64 \
	"if (byte < USERFS_MOUNT_NAME_MIN_BYTE || byte > USERFS_MOUNT_NAME_MAX_BYTE)" \
	"if (byte < 0x20U || byte > USERFS_MOUNT_NAME_MAX_BYTE)"

# M12: omit INT64_MAX / 512 upper-bound check on attr->blocks.
mutate M12 -m64 \
	"if (attr->blocks > USERFS_BLOCKS_MAX)
		return EIO;" \
	"if (0 && attr->blocks > USERFS_BLOCKS_MAX)
		return EIO;"

# M13: omit reserved != 0 check in userfs_check_buffer().
mutate M13 -m64 \
	"if (buffer->reserved != 0U)
		return EINVAL;" \
	"if (0 && buffer->reserved != 0U)
		return EINVAL;"

# M14: omit UINTPTR_MAX check in userfs_check_buffer() (verified on 32-bit).
mutate M14 -m32 \
	"if (buffer->address > (uint64_t)UINTPTR_MAX)
		return EFAULT;" \
	"if (0 && buffer->address > (uint64_t)UINTPTR_MAX)
		return EFAULT;"

# M15: omit space blocks * block_size overflow/cap check in userfs_check_space().
mutate M15 -m64 \
	"if (space->blocks > max_blocks)
		return EINVAL;" \
	"if (0 && space->blocks > max_blocks)
		return EINVAL;"

# M16: omit padding-zero check in userfs_check_entry().
mutate M16 -m64 \
	"if (padding_zero == 0)
		return EIO;" \
	"if (0 && padding_zero == 0)
		return EIO;"

echo "checks: $total"
if [ "$total" -eq 0 ] || [ "$survived" -ne 0 ]; then
	echo "userfs-check-host-test-mutations.sh: FAIL"
	exit 1
fi
echo "userfs-check-host-test-mutations.sh: PASS"
