#!/bin/sh
# Builds tests/account-long-line-host-test.c with src/libc/account.c as a
# static-style build (no special TLS macro required) and runs it under
# ASan + UBSan (+ LSan).
#
#   sh tests/account-long-line-host-test.sh [SRC [WORKDIR]]
#
# SRC is the account.c to test (default src/libc/account.c).  Nothing is
# removed: without a WORKDIR a new directory is created under build/tmp.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=${1:-$ROOT/src/libc/account.c}
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${2:-$(mktemp -d "$ROOT/build/tmp/account-long-line.XXXXXX")}
mkdir -p "$WORK"

rename=
for name in getpwnam getpwuid getpwnam_r getpwuid_r setpwent getpwent endpwent \
	getgrnam getgrgid getgrnam_r getgrgid_r setgrent getgrent endgrent getgrouplist initgroups \
	getspnam getspnam_r setspent getspent endspent; do
	rename="$rename -D$name=zed_$name"
done

nonnull_warn=-Wno-tautological-pointer-compare
if "$CC" --version 2>&1 | grep -qi gcc; then
	nonnull_warn=-Wno-nonnull-compare
fi

SAN="-O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE -fsanitize=address,undefined -fno-sanitize-recover=all"

# Static-style build without any conditional TLS macro; account.c uses _Thread_local directly.
# shellcheck disable=SC2086
"$CC" $SAN "$nonnull_warn" $rename \
	-Dfopen=test_fopen -Dsetgroups=test_setgroups -Dmalloc=test_malloc -Drealloc=test_realloc \
	-include stdint.h -include stdio.h -include stdlib.h -I"$ROOT/src/libc" \
	-c "$SRC" -o "$WORK/account.o"
# shellcheck disable=SC2086
"$CC" $SAN -DTEST_WITH_THREADS -pthread \
	"$ROOT/tests/account-long-line-host-test.c" "$WORK/account.o" \
	-o "$WORK/account-long-line-host-test"
TMPDIR="$WORK" timeout 60 "$WORK/account-long-line-host-test"
