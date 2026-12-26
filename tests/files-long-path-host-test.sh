#!/bin/sh
# Builds and runs tests/files-long-path-host-test.c (with task.c, trash.c,
# mounts.c and clip.c) under ASan and UBSan on the Linux host.
#   sh tests/files-long-path-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
tree="$(pwd -P)"
if [ $# -ge 1 ]; then
	out="$1"
else
	out="$tree/build/tmp/files-long-path"
fi
mkdir -p "$out" || { echo "files-long-path-host-test: FAIL (mkdir)"; exit 1; }
out="$(cd "$out" && pwd -P)"

run_dir="$(mktemp -d "$out/run.XXXXXX")" || { echo "files-long-path-host-test: FAIL (mktemp)"; exit 1; }
other_dir=""
if [ -d /dev/shm ] && [ -w /dev/shm ]; then
	other_dir="$(mktemp -d /dev/shm/files-long-path.XXXXXX 2>/dev/null || true)"
fi

cleanup() {
	if [ -n "$other_dir" ] && [ -d "$other_dir" ]; then
		rm -rf "$other_dir"
	fi
	if [ -d "$run_dir" ]; then
		rm -rf "$run_dir"
	fi
}
trap cleanup EXIT

${CC:-clang} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I. -Iapps/keiland/include -Iuserland/desktop/files \
	tests/files-long-path-host-test.c \
	userland/desktop/files/task.c \
	userland/desktop/files/trash.c \
	userland/desktop/files/mounts.c \
	userland/desktop/files/clip.c \
	-o "$out/test" || { echo "files-long-path-host-test: FAIL (build)"; exit 1; }

timeout 60 "$out/test" "$run_dir" "$other_dir"
