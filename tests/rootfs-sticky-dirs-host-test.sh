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

for name in tmp shm var/tmp; do
	mode=$(stat -c %a "$tree/$name" 2>/dev/null)
	if [ "$mode" = 1777 ]; then
		echo "ok   tree /$name $mode"
	else
		echo "FAIL tree /$name mode '$mode', want 1777"
		failures=$((failures + 1))
	fi
done

if [ -n "$image" ]; then
	if command -v fls >/dev/null 2>&1 && command -v istat >/dev/null 2>&1; then
		var=$(fls -f ufs2 "$image" | awk '{n = $2; sub(":", "", n); if ($3 == "var") print n}' | head -n 1)
		tmp=$(fls -f ufs2 "$image" "$var" | awk '{n = $2; sub(":", "", n); if ($3 == "tmp") print n}' | head -n 1)
		if [ -z "$tmp" ]; then
			echo "FAIL image has no /var/tmp"
			failures=$((failures + 1))
		else
			mode=$(istat -f ufs2 "$image" "$tmp" | sed -n 's/^mode: //p')
			if [ "$mode" = drwxrwxrwt ]; then
				echo "ok   image /var/tmp $mode"
			else
				echo "FAIL image /var/tmp mode '$mode', want drwxrwxrwt"
				failures=$((failures + 1))
			fi
		fi
	else
		echo "skip image (fls/istat not installed)"
	fi
fi

if [ "$failures" -ne 0 ]; then
	echo "rootfs-sticky-dirs-host-test: FAIL ($failures)"
	exit 1
fi
echo "rootfs-sticky-dirs-host-test: PASS"
