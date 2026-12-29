#!/bin/sh
# Builds and runs tests/arm64-classify-host-test.c against arm64_classify()
# cut out of src/hal/arm64/int.c under ASan and UBSan.
#
#   sh tests/arm64-classify-host-test.sh [WORKDIR]
#
# Nothing is removed: temporary files stay in WORKDIR (default build/tmp).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/arm64-classify}
CC=${CC:-clang}
mkdir -p "$WORK"

# Cuts arm64_classify() out of src/hal/arm64/int.c.
awk '
	{ lines[NR] = $0 }
	END {
		for (i = 1; i <= NR; i++)
			if (index(lines[i], "arm64_classify(") == 1) {
				for (j = i - 1; j <= NR; j++) {
					print lines[j]
					if (lines[j] == "}")
						break
				}
				exit
			}
	}' "$ROOT/src/hal/arm64/int.c" >"$WORK/arm64-classify.inc"

if ! grep -q "arm64_classify(" "$WORK/arm64-classify.inc"; then
	echo "arm64_classify NOT FOUND"
	exit 1
fi

if ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$WORK" -I"$ROOT/include" -I"$ROOT/src/hal/arm64" \
    "$ROOT/tests/arm64-classify-host-test.c" -o "$WORK/test"; then
	echo "arm64-classify-host-test: FAIL (build)"
	exit 1
fi

timeout 60 "$WORK/test"
