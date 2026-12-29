#!/bin/sh
# Builds and runs tests/online-json-host-test.c with ASan and UBSan against
# userland/desktop/libonline/json.c and userland/desktop/mediastorage/json.c.
#
#   sh tests/online-json-host-test.sh OUTDIR
#
# The last line is "online-json: PASS" or "online-json: FAIL (number)".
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

FLAGS="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all"

# shellcheck disable=SC2086
"$CC" $FLAGS -I"$ROOT" \
	"$ROOT/tests/online-json-host-test.c" \
	"$ROOT/userland/desktop/libonline/json.c" \
	"$ROOT/userland/desktop/mediastorage/json.c" \
	-o "$OUT/online-json-host-test"

if ! timeout 60 "$OUT/online-json-host-test"; then
	echo "online-json: FAIL (1)"
	exit 1
fi
