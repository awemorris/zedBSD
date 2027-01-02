#!/bin/sh
# Builds and runs tests/account-admin-autologin-host-test.c (account-admin's
# edit.c and main.c unchanged) under ASan and UBSan, from the top of the tree.
# The account files and the automatic login's are under the output directory,
# never under /etc.  Nothing is removed; each run works in a new directory.
# Last line: PASS or FAIL.
#   sh tests/account-admin-autologin-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/account-admin-autologin}
mkdir -p "$out"
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I. -Iinclude -Iuserland/base \
    -DACCOUNT_SHADOW_LOCK="\"$out/shadow.lock\"" \
    -DACCOUNT_PASSWD_FILE="\"$out/passwd\"" \
    -DACCOUNT_GROUP_FILE="\"$out/group\"" \
    -DACCOUNT_SHADOW_PATH="\"$out/shadow\"" \
    userland/base/account-admin/edit.c \
    userland/base/common/account.c userland/base/login/verify.c \
    userland/base/passkey/record.c userland/base/passkey/request.c \
    tests/account-admin-autologin-host-test.c -o "$out/test" -lcrypt ||
	{ echo "FAIL (build)"; exit 1; }
run=$(mktemp -d "$out/r.XXXXXX")
timeout 60 "$out/test" "$run"
