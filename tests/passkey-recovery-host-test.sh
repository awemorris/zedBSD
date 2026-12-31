#!/bin/sh
# Builds and runs, under ASan and UBSan from the top of the tree,
# tests/passkey-recovery-host-test.c with userland/base/passkey/recovery.c,
# userland/base/passkey/request.c and userland/base/common/account.c: making,
# reading and hashing a recovery code.  The compiler is $CC, cc by default.
# Nothing is removed: a new directory is made under build/tmp.  The last line
# is "passkey-recovery-host-test: PASS (...)" or FAIL; exits 2 if it cannot
# build.
#   sh tests/passkey-recovery-host-test.sh
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=$(mktemp -d "$ROOT/build/tmp/passkey-recovery.XXXXXX")
FLAGS="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Wno-format-truncation -fsanitize=address,undefined -fno-sanitize-recover=all"

# shellcheck disable=SC2086
${CC:-cc} $FLAGS -I"$ROOT" -o "$WORK/passkey-recovery-host-test" \
	"$ROOT/tests/passkey-recovery-host-test.c" "$ROOT/userland/base/passkey/recovery.c" \
	"$ROOT/userland/base/passkey/request.c" "$ROOT/userland/base/common/account.c" -lcrypt ||
	{ echo "passkey-recovery-host-test: FAIL (build)"; exit 2; }
TMPDIR="$WORK" timeout 120 "$WORK/passkey-recovery-host-test"
