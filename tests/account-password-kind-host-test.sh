#!/bin/sh
# Builds and runs, under ASan and UBSan from the top of the tree,
# tests/account-password-kind-host-test.c with
# userland/base/common/account.c: what the password field of a shadow line
# stands for.  The compiler is $CC, cc by default.  Nothing is removed: a new
# directory is made under build/tmp.  The last line is
# "account-password-kind-host-test: PASS (...)" or FAIL; exits 2 if it cannot
# build.
#   sh tests/account-password-kind-host-test.sh
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=$(mktemp -d "$ROOT/build/tmp/account-password-kind.XXXXXX")
FLAGS="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all"

# shellcheck disable=SC2086
${CC:-cc} $FLAGS -I"$ROOT" -o "$WORK/account-password-kind-host-test" \
	"$ROOT/tests/account-password-kind-host-test.c" "$ROOT/userland/base/common/account.c" -lcrypt ||
	{ echo "account-password-kind-host-test: FAIL (build)"; exit 2; }
TMPDIR="$WORK" timeout 60 "$WORK/account-password-kind-host-test"
