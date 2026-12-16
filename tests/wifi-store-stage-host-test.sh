#!/bin/sh
# Builds and runs tests/wifi-store-stage-host-test.c against the credential
# store (userland/base/net/wifi-store.c, wifi-conf.c) and networkd's decision
# about a refused key (userland/base/networkd/wifi-refusal.c) under ASan and UBSan,
# from the top of the tree.  Last line: PASS or FAIL.
#   sh tests/wifi-store-stage-host-test.sh [BUILD_DIR]
# STORE_C, CONF_C and REFUSAL_C name other copies of the sources (the mutation check).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/wifi-store-stage}
mkdir -p "$out"
${CC:-cc} -std=c11 -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE \
    -DWIFI_STORE_TESTING -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I. \
    ${STORE_C:-userland/base/net/wifi-store.c} \
    ${CONF_C:-userland/base/net/wifi-conf.c} \
    ${REFUSAL_C:-userland/base/networkd/wifi-refusal.c} \
    tests/wifi-store-stage-host-test.c -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
work=$(mktemp -d "$out/store.XXXXXX") || { echo "FAIL (mktemp)"; exit 1; }
chmod 700 "$work"
ASAN_OPTIONS=detect_leaks=0 timeout 120 "$out/test" "$work" >"$out/run.log" 2>&1
status=$?
tail -20 "$out/run.log"
[ "$status" -eq 0 ] || echo "FAIL (exit $status)"
exit "$status"
