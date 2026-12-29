#!/bin/sh
# Builds and runs tests/cloud-parts-host-test.c against
# userland/desktop/cloudsync/{hash,names,ranges,item}.c,
# userland/desktop/libonline/json.c, and userland/desktop/mediastorage/json.c.
#
#   sh tests/cloud-parts-host-test.sh OUTDIR
#
# The last line is "cloud-parts: PASS" or "cloud-parts: FAIL (number)".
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

FLAGS="-std=c11 -D_DEFAULT_SOURCE -O2 -g -Wall -Wextra -Werror"

# shellcheck disable=SC2086
"$CC" $FLAGS -I"$ROOT" \
	"$ROOT/tests/cloud-parts-host-test.c" \
	"$ROOT/userland/desktop/cloudsync/hash.c" \
	"$ROOT/userland/desktop/cloudsync/names.c" \
	"$ROOT/userland/desktop/cloudsync/ranges.c" \
	"$ROOT/userland/desktop/cloudsync/item.c" \
	"$ROOT/userland/desktop/libonline/json.c" \
	"$ROOT/userland/desktop/mediastorage/json.c" \
	-o "$OUT/cloud-parts-host-test"

if ! timeout 60 "$OUT/cloud-parts-host-test"; then
	echo "cloud-parts: FAIL (1)"
	exit 1
fi
