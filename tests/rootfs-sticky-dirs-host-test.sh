#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Host test that the root's sticky directories (tmp, shm and var/tmp; BUG-790
# was a root with no /var/tmp) are mode 1777 in the staged tree and, when an
# UFS image is given, in the image.  The image is read with the Sleuth Kit's
# fls and istat; with neither installed the image is not checked and the
# test says so.
#
#   sh tests/rootfs-sticky-dirs-host-test.sh build/rootfs [build/x86_64-native-root.ufs]

tree=$1
image=$2
failures=0

if [ -z "$tree" ] || [ ! -d "$tree" ]; then
	echo "usage: rootfs-sticky-dirs-host-test.sh TREE [IMAGE]" >&2
	exit 2
fi

for name in tmp shm var/mail var/tmp; do
	mode=$(stat -c %a "$tree/$name" 2>/dev/null)
	if [ "$mode" = 1777 ]; then
		echo "ok   tree /$name $mode"
	else
		echo "FAIL tree /$name mode '$mode', want 1777"
		failures=$((failures + 1))
	fi
done

# The Sleuth Kit's fls may print junk after a name (it shows "mail" and "home"
# as "mail^^" and "homea"), so a name matches by its prefix.
#
# Echoes the mode istat shows for the directory NAME (one or two components
# under the root), or nothing when the image has no such directory.
image_mode() {
	LC_ALL=C; export LC_ALL
	parent=
	for part in $(echo "$1" | tr / ' '); do
		inode=$(fls -f ufs2 "$image" $parent | awk -v want="$part" '{n = $2; sub(":", "", n); if (index($3, want) == 1) print n}' | head -n 1)
		if [ -z "$inode" ]; then
			return 0
		fi
		parent=$inode
	done
	istat -f ufs2 "$image" "$parent" | sed -n 's/^mode: //p'
}

if [ -n "$image" ]; then
	if command -v fls >/dev/null 2>&1 && command -v istat >/dev/null 2>&1; then
		for name in tmp shm var/mail var/tmp; do
			mode=$(image_mode "$name")
			if [ "$mode" = drwxrwxrwt ]; then
				echo "ok   image /$name $mode"
			else
				echo "FAIL image /$name mode '$mode', want drwxrwxrwt"
				failures=$((failures + 1))
			fi
		done
	else
		echo "skip image (fls/istat not installed)"
	fi
fi

if [ "$failures" -ne 0 ]; then
	echo "rootfs-sticky-dirs-host-test: FAIL ($failures)"
	exit 1
fi
echo "rootfs-sticky-dirs-host-test: PASS"
