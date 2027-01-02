#!/bin/sh
# Builds and runs tests/cloud-arena-host-test.c against
# userland/desktop/cloudsync/arena.c, once plainly and once under ASan and UBSan
# with the given-back places poisoned.
#
#   sh tests/cloud-arena-host-test.sh OUTDIR
#
# The last line is "cloud-arena: PASS" or "cloud-arena: FAIL (number)".
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
if [ $# -ne 1 ]; then
	echo "usage: $0 OUTDIR" >&2
	exit 2
fi

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$1"
OUT=$(cd "$1" && pwd -P)
CC=${CC:-cc}

FLAGS="-std=c11 -D_DEFAULT_SOURCE -O2 -g -Wall -Wextra -Werror -DCL_ARENA_TEST_HOOKS"
ASAN="-DCL_ARENA_POISON -fsanitize=address,undefined -fno-sanitize-recover=all"

# shellcheck disable=SC2086
"$CC" $FLAGS -I"$ROOT" \
	"$ROOT/tests/cloud-arena-host-test.c" \
	"$ROOT/userland/desktop/cloudsync/arena.c" \
	-o "$OUT/cloud-arena-host-test"
# shellcheck disable=SC2086
"$CC" $FLAGS $ASAN -I"$ROOT" \
	"$ROOT/tests/cloud-arena-host-test.c" \
	"$ROOT/userland/desktop/cloudsync/arena.c" \
	-o "$OUT/cloud-arena-host-test-asan"

for program in cloud-arena-host-test cloud-arena-host-test-asan; do
	echo "== $program"
	if ! timeout 300 "$OUT/$program"; then
		echo "cloud-arena: FAIL (1)"
		exit 1
	fi
done
