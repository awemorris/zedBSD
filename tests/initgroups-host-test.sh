#!/bin/sh
# Builds src/libc/account.c for the host and runs tests/initgroups-host-test.c
# against its initgroups and getgrgid_r.
#
#   sh tests/initgroups-host-test.sh [ACCOUNT_C [WORKDIR]]
#
# ACCOUNT_C defaults to the tree's file (the mutation check gives another).
# Every public name account.c defines is changed to zed_<name> so that the
# host's C library is left alone.  The last line is
# `initgroups-host-test: PASS` or `FAIL`; exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
ACCOUNT_C=${1:-$ROOT/src/libc/account.c}
WORK=${2:-$ROOT/build/tmp/initgroups}
mkdir -p "$WORK" || exit 2
WORK=$(cd "$WORK" && pwd) || exit 2

CFLAGS="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Wno-nonnull-compare -Wno-unused-function -include stdint.h -include shadow.h -I$ROOT -I$ROOT/src/libc"
cc $CFLAGS -c "$ACCOUNT_C" -o "$WORK/account-plain.o" || exit 2
defs=
for name in $(nm --defined-only -g "$WORK/account-plain.o" | awk 'NF == 3 { print $3 }' | sort -u); do
	defs="$defs -D$name=zed_$name"
done
cc $CFLAGS $defs -Dfopen=zed_test_fopen -Dsetgroups=zed_test_setgroups -c "$ACCOUNT_C" -o "$WORK/account.o" || exit 2
cc -std=gnu11 -O1 -g -Wall -Wextra -c "$ROOT/tests/initgroups-host-test.c" -o "$WORK/test.o" || exit 2
cc "$WORK/test.o" "$WORK/account.o" -o "$WORK/test" -lpthread || exit 2

printf '' > "$WORK/group"
if timeout 60 "$WORK/test" "$WORK/group"; then
	echo "initgroups-host-test: PASS"
	exit 0
fi
echo "initgroups-host-test: FAIL"
exit 1
