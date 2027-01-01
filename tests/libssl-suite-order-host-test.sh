#!/bin/sh
# Builds and runs tests/libssl-suite-order-host-test.c with libssl's
# sslc-tls.c under ASan and UBSan, from the top of the tree.  Last line:
# PASS or FAIL.
#   sh tests/libssl-suite-order-host-test.sh [BUILD_DIR]
# TLS_C names another copy of the source (the check that the test can fail).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/libssl-suite-order}
mkdir -p "$out"
${CC:-cc} -std=gnu99 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Iuserland/base/libssl \
    "${TLS_C:-userland/base/libssl/sslc-tls.c}" \
    tests/libssl-suite-order-host-test.c -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test"
