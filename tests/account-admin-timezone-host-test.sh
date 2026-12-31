#!/bin/sh
# Builds and runs tests/account-admin-timezone-host-test.c (account-admin's
# edit.c and main.c unchanged) under ASan and UBSan, from the top of the tree.
# Last line: PASS or FAIL.
#   sh tests/account-admin-timezone-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/account-admin-timezone}
mkdir -p "$out"
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I. -Iinclude -Iuserland/base \
    -DACCOUNT_SHADOW_LOCK="\"$out/shadow.lock\"" \
    ${EDIT_C:-userland/base/account-admin/edit.c} \
    userland/base/common/account.c userland/base/login/verify.c \
    userland/base/passkey/record.c userland/base/passkey/request.c \
    tests/account-admin-timezone-host-test.c -o "$out/test" -lcrypt ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test"
