#!/bin/sh
# Builds and runs tests/keiland-users-automatic-host-test.c (the zedBSD
# backend's account-zedbsd.c compiled unchanged, with the shared users.c)
# under ASan and UBSan, from the top of the tree.  The file of the automatic
# login is under the output directory, never under /etc.  Nothing is removed;
# each run works in a new directory.  Last line: PASS or FAIL.
#   sh tests/keiland-users-automatic-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
base=${1:-build/tmp/keiland-users-automatic}
mkdir -p "$base"
out=$(mktemp -d "$base/r.XXXXXX")
mkdir -p "$out/include"
ln -s "$PWD/include/libc/keiland" "$out/include/keiland"
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -DACCOUNT_AUTOLOGIN_FILE="\"$out/autologin\"" -I. -I"$out/include" \
    tests/keiland-users-automatic-host-test.c userland/desktop/wayland/backend/machine/users.c \
    userland/desktop/wayland/backend/machine/machine.c -o "$out/test" -pthread ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test" "$out/autologin"
