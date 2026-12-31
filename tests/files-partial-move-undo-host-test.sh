#!/bin/sh
# Builds and runs tests/files-partial-move-undo-host-test.c under ASan and
# UBSan from the top of the tree.  Every file is created below BUILD_DIR,
# which must be an absolute path resolving below this tree's build/tmp.
#   sh tests/files-partial-move-undo-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
tree="$(pwd -P)"
if [ $# -ge 1 ]; then
	out="$1"
else
	out="$tree/build/tmp/files-partial-move-undo"
fi
if [ -z "$out" ]; then
	echo "FAIL (empty build dir)"
	exit 1
fi
case "$out" in
	/*) ;;
	*)
		echo "FAIL (build dir is not absolute: $out)"
		exit 1
		;;
esac
resolved="$(realpath -m -- "$out" 2>/dev/null)" || {
	echo "FAIL (cannot resolve build dir: $out)"
	exit 1
}
case "$resolved" in
	"$tree/build/tmp/"?*) ;;
	*)
		echo "FAIL (build dir is not below $tree/build/tmp: $resolved)"
		exit 1
		;;
esac
mkdir -p "$resolved"
out="$resolved"
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I. -Iapps/keiland/include -Iuserland/desktop/files \
    -Wl,--wrap=stat -Wl,--wrap=lstat -Wl,--wrap=fstat -Wl,--wrap=rename -Wl,--wrap=renameat2 \
    tests/files-partial-move-undo-host-test.c \
    userland/desktop/files/actions.c \
    userland/desktop/libkeiland/translate.c \
    userland/desktop/files/undo.c \
    userland/desktop/files/task.c \
    userland/desktop/files/task-run.c \
    userland/desktop/files/work.c -pthread \
    userland/desktop/files/trash.c \
    userland/desktop/files/mounts.c \
    userland/desktop/files/clip.c -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test" "$out"