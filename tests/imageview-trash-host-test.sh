#!/bin/sh
# Builds and runs tests/imageview-trash-host-test.c from the top of the tree.
#   sh tests/imageview-trash-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out="${1:-$(pwd -P)/build/tmp/imageview-trash}"
mkdir -p "$out"
home="$(mktemp -d "$out/home.XXXXXX")" || exit 1
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -ffunction-sections -Wl,--gc-sections \
    -I. -Iapps/keiland/include -Iuserland/desktop/files \
    tests/imageview-trash-host-test.c \
    userland/desktop/imageview/share.c \
    userland/desktop/files/trash.c \
    userland/desktop/files/task.c \
    userland/desktop/files/mounts.c -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test" "$home"
