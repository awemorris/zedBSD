#!/bin/sh
# Builds and runs tests/networkd-wifi-leave-host-test.c against the functions
# of networkd's main.c that end a session's Wi-Fi and retry a teardown, under
# ASan and UBSan, from the top of the tree.  Last line: PASS or FAIL.
#   sh tests/networkd-wifi-leave-host-test.sh [BUILD_DIR]
# MAIN_C names another copy of main.c (the check that the test can fail).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/networkd-wifi-leave}
main=${MAIN_C:-userland/base/networkd/main.c}
mkdir -p "$out"

# The functions under test, each from its return type to its closing brace.
: >"$out/functions.inc"
for name in wifi_policy_take retry_managed_retirement wifi_session_close; do
	awk -v name="$name" '
		$0 == name "(" { print previous; inside = 1 }
		inside { print }
		inside && /^}/ { exit }
		{ previous = $0 }' "$main" >>"$out/functions.inc"
done

${CC:-cc} -std=gnu99 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$out" -I. -Itests/networkd-host-include -Iinclude \
    userland/base/networkd/managed-wlan.c \
    tests/networkd-wifi-leave-host-test.c -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test" >"$out/run.log" 2>&1
status=$?
tail -20 "$out/run.log"
[ "$status" -eq 0 ] || echo "FAIL (exit $status)"
exit "$status"
