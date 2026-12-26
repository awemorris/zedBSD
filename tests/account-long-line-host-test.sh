#!/bin/sh
# Builds tests/account-long-line-host-test.c with src/libc/account.c in both
# TLS-enabled (multithreaded) and non-TLS (process-wide) configurations, and
# runs both under ASan + UBSan (+ LSan).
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

# 1. TLS-enabled multithreaded build (tests thread-exit cleanup and key destructor).
# shellcheck disable=SC2086
"$CC" $SAN "$nonnull_warn" -DKERN_STATIC_TLS $rename \
	-Dfopen=test_fopen -Dsetgroups=test_setgroups -Dmalloc=test_malloc -Drealloc=test_realloc \
	-include stdint.h -include stdio.h -include stdlib.h -I"$ROOT/src/libc" \
	-c "$SRC" -o "$WORK/account-tls.o"
# shellcheck disable=SC2086
"$CC" $SAN -DTEST_WITH_THREADS -pthread \
	"$ROOT/tests/account-long-line-host-test.c" "$WORK/account-tls.o" \
	-o "$WORK/account-long-line-tls-test"
TMPDIR="$WORK" timeout 60 "$WORK/account-long-line-tls-test"

# 2. Non-TLS build (ACCOUNT_THREAD_LOCAL empty: process-wide buffers).
# shellcheck disable=SC2086
"$CC" $SAN "$nonnull_warn" $rename \
	-Dfopen=test_fopen -Dsetgroups=test_setgroups -Dmalloc=test_malloc -Drealloc=test_realloc \
	-include stdint.h -include stdio.h -include stdlib.h -I"$ROOT/src/libc" \
	-c "$SRC" -o "$WORK/account-notls.o"
# shellcheck disable=SC2086
"$CC" $SAN -pthread \
	"$ROOT/tests/account-long-line-host-test.c" "$WORK/account-notls.o" \
	-o "$WORK/account-long-line-notls-test"
TMPDIR="$WORK" timeout 60 "$WORK/account-long-line-notls-test"
