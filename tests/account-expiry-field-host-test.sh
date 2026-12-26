#!/bin/sh
# Builds tests/account-expiry-field-host-test.c with the shadow lookup of libc
# (renamed so that it does not meet the host's), the expiry rule of the
# programs that check a password, and the changes passwd and account-admin make
# to the text of the file, and runs it.
#
#   sh tests/account-expiry-field-host-test.sh [ACCOUNT_C [EDIT_C]]
#
# The two operands are other sources to test.  Nothing is removed: a new
# directory is made under build/tmp.  The last line is
# "account-expiry-field-host-test: PASS (...)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
ACCOUNT=${1:-$ROOT/src/libc/account.c}
EDIT=${2:-$ROOT/userland/base/account-admin/edit.c}
CC=${CC:-cc}
mkdir -p "$ROOT/build/tmp"
WORK=$(mktemp -d "$ROOT/build/tmp/account-expiry-field.XXXXXX")
FLAGS="-std=gnu17 -O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE -fsanitize=address,undefined -fno-sanitize-recover=all"

# The names under test, declared and defined under the test's own.
rename=
for name in getpwnam getpwuid getpwnam_r getpwuid_r setpwent getpwent endpwent \
	getgrnam getgrgid getgrnam_r getgrgid_r setgrent getgrent endgrent getgrouplist initgroups \
	getspnam getspnam_r setspent getspent endspent; do
	rename="$rename -D$name=zed_$name"
done
# shellcheck disable=SC2086
"$CC" $FLAGS -Wno-nonnull-compare $rename -Dfopen=test_fopen -include stdint.h -include stdio.h \
	-I"$ROOT/src/libc" -c "$ACCOUNT" -o "$WORK/libc-account.o"
# shellcheck disable=SC2086
"$CC" $FLAGS -I"$ROOT" -I"$ROOT/include" -I"$ROOT/userland/base/account-admin" -o "$WORK/account-expiry-field-host-test" \
	"$ROOT/tests/account-expiry-field-host-test.c" "$WORK/libc-account.o" "$EDIT" \
	"$ROOT/userland/base/common/account.c" "$ROOT/userland/base/login/verify.c" -lcrypt
TMPDIR="$WORK" timeout 60 "$WORK/account-expiry-field-host-test"
