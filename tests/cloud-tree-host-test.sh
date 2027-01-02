#!/bin/sh
# Builds and runs tests/cloud-tree-host-test.c against
# userland/desktop/cloudsync/{tree,arena,order,names,item,ranges}.c,
# userland/desktop/libonline/json.c, and userland/desktop/mediastorage/json.c.
#
#   sh tests/cloud-tree-host-test.sh OUTDIR
#
# It runs once plainly, once under ASan and UBSan with the given-back places of
# the arena poisoned, and once more under them with the tree's pass counts
# starting near their end, so that they come round.  The last line is "cloud-tree: PASS" or "cloud-tree:
# FAIL (number)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
if [ $# -ne 1 ]; then
	echo "usage: $0 OUTDIR" >&2
	exit 2
fi

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$1"
OUT=$(cd "$1" && pwd -P)
CC=${CC:-cc}

FLAGS="-std=c11 -D_DEFAULT_SOURCE -O2 -g -Wall -Wextra -Werror -DCL_ARENA_TEST_HOOKS -DCL_TREE_TEST_HOOKS"
ASAN="-DCL_ARENA_POISON -fsanitize=address,undefined -fno-sanitize-recover=all"

build() {
	# shellcheck disable=SC2086
	"$CC" $FLAGS "$@" -I"$ROOT" \
		"$ROOT/tests/cloud-tree-host-test.c" \
		"$ROOT/userland/desktop/cloudsync/tree.c" \
		"$ROOT/userland/desktop/cloudsync/arena.c" \
		"$ROOT/userland/desktop/cloudsync/order.c" \
		"$ROOT/userland/desktop/cloudsync/names.c" \
		"$ROOT/userland/desktop/cloudsync/item.c" \
		"$ROOT/userland/desktop/cloudsync/ranges.c" \
		"$ROOT/userland/desktop/libonline/json.c" \
		"$ROOT/userland/desktop/mediastorage/json.c"
}

build -o "$OUT/cloud-tree-host-test"
# shellcheck disable=SC2086
build $ASAN -o "$OUT/cloud-tree-host-test-asan"
# shellcheck disable=SC2086
build $ASAN -DTEST_TREE_GEN='(UINT32_MAX-1000U)' -o "$OUT/cloud-tree-host-test-round"

echo "== cloud-tree-host-test"
if ! timeout 120 "$OUT/cloud-tree-host-test"; then
	echo "cloud-tree: FAIL (1)"
	exit 1
fi
echo "== cloud-tree-host-test-asan"
if ! timeout 600 "$OUT/cloud-tree-host-test-asan"; then
	echo "cloud-tree: FAIL (1)"
	exit 1
fi
echo "== cloud-tree-host-test-round"
if ! timeout 600 "$OUT/cloud-tree-host-test-round"; then
	echo "cloud-tree: FAIL (1)"
	exit 1
fi
