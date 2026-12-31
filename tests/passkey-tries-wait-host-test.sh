#!/bin/sh
# Builds and runs, under ASan and UBSan from the top of the tree,
# tests/passkey-tries-wait-host-test.c with userland/base/passkey/tries.c: the
# count of wrong PINs, and the wait between tries of an account without a
# password.  The counts are files of a new directory under build/tmp; nothing
# is removed.  The compiler is $CC, cc by default.  The last line is
# "passkey-tries-wait-host-test: PASS (...)" or FAIL; exits 2 if it cannot
# build.
#   sh tests/passkey-tries-wait-host-test.sh
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=$(mktemp -d "$ROOT/build/tmp/passkey-tries-wait.XXXXXX")
FLAGS="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Wno-format-truncation -fsanitize=address,undefined -fno-sanitize-recover=all"

# shellcheck disable=SC2086
${CC:-cc} $FLAGS -I"$ROOT" -DPASSKEY_TRIES_DIRECTORY="\"$WORK/tries\"" -o "$WORK/passkey-tries-wait-host-test" \
	"$ROOT/tests/passkey-tries-wait-host-test.c" "$ROOT/userland/base/passkey/tries.c" ||
	{ echo "passkey-tries-wait-host-test: FAIL (build)"; exit 2; }
TMPDIR="$WORK" timeout 120 "$WORK/passkey-tries-wait-host-test"
