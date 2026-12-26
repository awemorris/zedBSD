#!/bin/sh
# Builds tests/account-lookup-host-test.c with the account file lookups of libc,
# renamed so that they do not meet the host's, and runs it.
#
#   sh tests/account-lookup-host-test.sh [SRC [WORKDIR]]
#
# SRC is the account.c to test (default src/libc/account.c).  Nothing is removed:
# without a WORKDIR a new directory is made under build/tmp.  The last line is
# "account-lookup-host-test: PASS (...)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=${1:-$ROOT/src/libc/account.c}
CC=${CC:-cc}
mkdir -p "$ROOT/build/tmp"
WORK=${2:-$(mktemp -d "$ROOT/build/tmp/account-lookup.XXXXXX")}
mkdir -p "$WORK"

# The names under test, declared and defined under the test's own.
rename=
for name in getpwnam getpwuid getpwnam_r getpwuid_r setpwent getpwent endpwent \
	getgrnam getgrgid getgrnam_r getgrgid_r setgrent getgrent endgrent getgrouplist initgroups \
	getspnam getspnam_r setspent getspent endspent; do
	rename="$rename -D$name=zed_$name"
done
# shellcheck disable=SC2086
"$CC" -O1 -g -Wall -Wextra -Werror -Wno-nonnull-compare -D_GNU_SOURCE -fsanitize=address,undefined -fno-sanitize-recover=all \
	$rename -Dfopen=test_fopen -include stdint.h -include stdio.h -I"$ROOT/src/libc" -c "$SRC" -o "$WORK/account.o"
"$CC" -O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE -fsanitize=address,undefined -fno-sanitize-recover=all \
	"$ROOT/tests/account-lookup-host-test.c" "$WORK/account.o" -o "$WORK/account-lookup-host-test"
TMPDIR="$WORK" timeout 60 "$WORK/account-lookup-host-test"
