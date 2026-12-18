#!/bin/sh
# Builds and runs tests/dhcp-record-host-test.c against net/dhcp.c under ASan
# and UBSan, from the top of the tree.  Last line: PASS or FAIL.
#   sh tests/dhcp-record-host-test.sh [BUILD_DIR]
# DHCP_C names another copy of the source (the mutation check).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/dhcp-record}
mkdir -p "$out"
${CC:-cc} -std=gnu99 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    '-DDHCP_RUNTIME_PARENT="run"' '-DDHCP_RUNTIME_DIRECTORY="run/dhcpc"' \
    '-DDHCP_RUNTIME_FORMAT="run/dhcpc/%s.dhcp4"' \
    '-DDHCP_RECORD_PARENT="db"' '-DDHCP_RECORD_DIRECTORY="db/dhcpc"' \
    '-DDHCP_RECORD_FORMAT="db/dhcpc/%s.dhcp4"' \
    -I. ${DHCP_C:-userland/base/net/dhcp.c} \
    tests/dhcp-record-host-test.c -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
cases=$(cd "$out" && pwd)/cases
mkdir -p "$cases"
timeout 60 "$out/test" "$cases" >"$out/run.log" 2>&1
status=$?
tail -20 "$out/run.log"
[ "$status" -eq 0 ] || echo "FAIL (exit $status)"
exit "$status"
