#!/bin/sh
# Builds and runs tests/files-trash-served-host-test.c under ASan and UBSan.
#   sh tests/files-trash-served-host-test.sh
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
out="$(pwd -P)/build/tmp/files-trash-served"
mkdir -p "$out" || exit 1
trash=${TRASH_SOURCE:-userland/desktop/files/trash.c}
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Wno-format-truncation \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Itests/files-trash-served -I. -Iapps/keiland/include -Iuserland/desktop/files \
    -Wl,--wrap=stat -Wl,--wrap=lstat \
    tests/files-trash-served-host-test.c \
    "$trash" \
    userland/desktop/files/mounts.c -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test" "$out"
