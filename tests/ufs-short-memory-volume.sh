# What the UFS host tests share: a formatted volume of each kind, fsck for the
# host, the script that checks a volume with it, and the build of a test with
# the kernel sources.
#
# A test sources this with ROOT, TREE, UFS, CC and WORK set (BUF, when set,
# replaces the buffer cache of TREE).  It leaves
# $WORK/plain.img and $WORK/tail.img, $WORK/fsck and $WORK/check.sh, and
# defines build_test SOURCE OUTPUT.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

# Refuses a work directory that another run already holds.
if ! mkdir "$WORK/.lock" 2>/dev/null; then
	if [ -f "$WORK/.lock/pid" ] && kill -0 "$(cat "$WORK/.lock/pid")" 2>/dev/null; then
		echo "WORK DIRECTORY IN USE: $WORK (pid $(cat "$WORK/.lock/pid"))" >&2
		exit 1
	fi
	rm -rf "$WORK/.lock"
	if ! mkdir "$WORK/.lock" 2>/dev/null; then
		echo "WORK DIRECTORY IN USE: $WORK" >&2
		exit 1
	fi
fi
echo "$$" > "$WORK/.lock/pid"
trap 'rm -rf "$WORK/.lock"' EXIT INT TERM

# The formatter, and one volume of each kind.
cat > "$WORK/format.c" <<'EOF'
#include "ufs-format.h"
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>
int
main(int argc, char **argv)
{
	uint64_t bytes = UINT64_C(33554432);
	int fd, error;

	if (argc != 3)
		return 2;
	if (argv[1][0] == '4')
		bytes = UINT64_C(67108864);
	if (argv[1][0] == 's')
		ufs_format_set_journal_mib(1);
	fd = open(argv[2], O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fd < 0 || ftruncate(fd, (off_t)bytes) != 0)
		return 1;
	if (argv[1][0] == 't')
		error = ufs_format_feature_write(fd, bytes);
	else if (argv[1][0] == '4')
		error = ufs_format_native_write(fd, bytes, 4096U);
	else
		error = ufs_format_write(fd, bytes);
	if (error != 0)
		printf("format: error %d\n", error);
	return error != 0;
}
EOF
if ! cc -std=gnu11 -O1 -w -I"$TREE" -I"$TREE/userland/base/mkfs" -I"$TREE/include" -idirafter "$TREE/include" \
    "$WORK/format.c" "$TREE/userland/base/mkfs/ufs-format.c" \
    "$TREE/userland/base/mkfs/ufs-super.c" "$TREE/userland/base/mkfs/ufs-endian.c" \
    -o "$WORK/format" >"$WORK/format.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/format.log)"
	exit 1
fi
"$WORK/format" plain "$WORK/plain.img" || exit 1
"$WORK/format" tail "$WORK/tail.img" || exit 1
"$WORK/format" 4kn "$WORK/4kn.img" || exit 1

# fsck, saying besides which way each map bit it finds wrong points.  The two
# lines are put into a copy of its source.
awk '
{ print }
/if \(used != marked\) \{$/ {
	print "printf(\"MAP inode %u %s\\n\", number, used ? \"used-shown-free\" : \"unused-shown-used\");"
}
/if \(is_free != marked\) \{$/ {
	print "printf(\"MAP block %llu %s\\n\", (unsigned long long)(start + local), is_free ? \"unused-shown-used\" : \"used-shown-free\");"
}
' "$TREE/userland/base/fsck/check.c" >"$WORK/check.c"
if [ "$(grep -c 'printf("MAP ' "$WORK/check.c")" != 2 ]; then
	echo "BUILD FAILED (fsck's map checks are not where the two lines go)"
	exit 1
fi
if ! cc -std=gnu11 -O1 -w -I"$TREE" -I"$TREE/userland/base/fsck" -I"$TREE/include" -idirafter "$TREE/include" \
    "$WORK/check.c" "$TREE/userland/base/fsck/directory.c" "$TREE/userland/base/fsck/main.c" \
    "$TREE/userland/base/fsck/volume.c" "$TREE/userland/base/mkfs/ufs-super.c" \
    "$TREE/userland/base/mkfs/ufs-endian.c" -o "$WORK/fsck" >"$WORK/fsck.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/fsck.log)"
	exit 1
fi

# Builds the test $1, with the sanitizers, as the program $2.
build_test()
{
	"$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
	    -isystem "$("$CC" -print-resource-dir)/include" -DKERN_UAPI_NATIVE -DKERN_TEST_CHECKPOINTS \
	    -ffunction-sections -fdata-sections -Wl,--gc-sections -Wl,--wrap=buf_flusher_hook \
	    ${TEST_FLAGS:-} \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -I"$TREE/include" -I"$TREE/include/libc" -I"$TREE/src" -I"$TREE/src/kern/fs" \
	    ${UFS:+"$UFS"} "${BUF:-$TREE/src/kern/block/buf.c}" "$TREE/src/kern/block/disk.c" \
	    "$TREE/src/kern/block/io.c" "$TREE/src/kern/vfs/mount.c" \
	    "$TREE/src/kern/vfs/inode.c" "$TREE/src/kern/vfs/file.c" \
	    "$TREE/src/kern/vfs/namecache.c" "$TREE/src/kern/vfs/quota.c" \
	    "$TREE/src/kern/shutdown.c" "$TREE/src/kern/vfs/shutdown-limit.c" \
	    "$1" -o "$2"
}

# What a place of each kind may leave for fsck: nothing where the call was
# done; where it answered failure, an inode that records fewer sectors than
# it has; where the volume stopped, maps and counts that show used what is
# free, and the mark that asks for a check; where unlinked files could not be
# freed (leaked), those files with the maps and counts that hold them, and
# the sectors as for a failure.  Exits 0 for a clean volume, 3 for only what
# the kind may leave, 1 for anything else, which it prints.
cat > "$WORK/check.sh" <<'EOF'
#!/bin/sh
kind=$1
image=$2
fsck_bin="$(dirname -- "$0")/fsck"
found=$("$fsck_bin" -n "$image" 2>&1)
status=$?
[ "$status" -eq 0 ] && exit 0
printf '%s\n' "$found" | awk -v kind="$kind" '
function bad() { if (++wrong <= 6) print "   " $0 }
BEGIN {
	noj3 = kind == "noj3-stopped"
	kept = kind == "stopped" || kind == "leaked" || noj3
	repaired = 0
}
/^MAP (inode|block) [0-9]+ unused-shown-used$/ { if (!kept) bad(); next }
/: inode [0-9]+ was unlinked but is still allocated; it is freed/ {
	if (noj3) { repaired = 1; next }
	if (kind != "leaked") bad()
	next
}
/: inode [0-9]+ is allocated but has no file type \(mode 00\); it is freed/ {
	if (noj3) { repaired = 1; next }
	bad()
	next
}
/: cylinder group [0-9]+: its maps or counts / {
	# (directories, blocks, inodes, fragments free) as recorded, then as found.
	text = $0
	sub(/.*its maps or counts \(/, "", text)
	gsub(/[^0-9]+/, " ", text)
	split(text, c, " ")
	if (!kept || c[1] != c[5] || c[2] * 8 + c[4] > c[6] * 8 + c[8] || c[3] > c[7]) bad()
	next
}
/: the superblock counts [0-9]+ .*, but the groups hold [0-9]+; corrected/ {
	recorded = $0; sub(/.*the superblock counts /, "", recorded); sub(/ .*/, "", recorded)
	held = $0; sub(/.*but the groups hold /, "", held); sub(/;.*/, "", held)
	if (!kept || /counts [0-9]+ directories/ || recorded + 0 > held + 0) bad()
	next
}
/: inode [0-9]+ records [0-9]+ sectors, but has [0-9]+; corrected/ {
	recorded = $0; sub(/.* records /, "", recorded); sub(/ .*/, "", recorded)
	held = $0; sub(/.*, but has /, "", held); sub(/;.*/, "", held)
	if (noj3) {
		if (recorded + 0 > held + 0) { repaired = 1; next }
		bad()
		next
	}
	if ((kind != "failed" && kind != "leaked") || recorded + 0 > held + 0) bad()
	next
}
/: the volume is marked as needing a check/ { if (kind != "stopped" && !noj3) bad(); next }
/: [0-9]+ problem\(s\) found; run fsck -y to repair them$/ { summed = 1; next }
{ bad() }
END {
	if (!summed) { print "   fsck did not finish"; exit 1 }
	if (wrong) exit 1
	exit repaired ? 4 : 3
}
'
rc=$?
if [ "$rc" -eq 4 ]; then
	copy="$image.repair"
	cp "$image" "$copy" || exit 1
	"$fsck_bin" -y "$copy" >/dev/null 2>&1
	if ! "$fsck_bin" -n "$copy" >/dev/null 2>&1; then
		echo "   post-fsck verification failed"
		rm -f "$copy"
		exit 1
	fi
	rm -f "$copy"
fi
exit "$rc"
EOF
