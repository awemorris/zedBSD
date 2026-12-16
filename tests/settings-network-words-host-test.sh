#!/bin/sh
# Builds and runs tests/settings-network-words-host-test.c against Settings'
# network-words.c under ASan and UBSan, from the top of the tree.  Last line:
# PASS or FAIL.
#   sh tests/settings-network-words-host-test.sh [BUILD_DIR]
# WORDS_C names another copy of the source (the mutation check).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/settings-network-words}
mkdir -p "$out"
${CC:-cc} -std=gnu99 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I. ${WORDS_C:-userland/desktop/settings/network-words.c} \
    tests/settings-network-words-host-test.c -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test" >"$out/run.log" 2>&1
status=$?
tail -20 "$out/run.log"
[ "$status" -eq 0 ] || echo "FAIL (exit $status)"
exit "$status"
